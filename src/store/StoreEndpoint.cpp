#include "node/store/StoreEndpoint.h"
#include "node/store/StoreScrubber.h"

#include "StoreGate.h"
#include "StoreWarningGate.h"

#include "common/LogText.h"
#include "common/Logger.h"
#include "common/ValueJson.h"
#include "core/net/RelaySignBytes.h"
#include "core/net/RelayStore.h"
#include "core/net/RelayStoreSignPayload.h"
#include "core/net/RelayStoreTransfer.h"

#include "amp/L3/ChannelSession.h"
#include "amp/link/ProtocolPort.h"

#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <variant>

namespace pp::node::store {
using namespace ::pp::core;
namespace {

using relay::RelayAnswer;

auto Log() {
  return logging::getLogger("pp-node");
}

/** Messages a channel may have waiting: the window's 4 chunks (a put's head and bytes each) and a little slack. */
constexpr size_t kMaxWaiting = 2 * kStoreMaxInFlight + 2;

Value U64Value(const uint64_t v) {
  return Value(static_cast<int64_t>(v));
}

std::vector<uint8_t> JsonMessage(const Object& object) {
  const std::string text = DumpJson(object);
  return {text.begin(), text.end()};
}

RelayAnswer Ok(Object body = {}) {
  RelayAnswer answer;
  answer.body = std::move(body);
  return answer;
}

/** A refusal of one chunk (`bad_chunk`, `blob_damaged`): `chunk` in its body, the channel kept. */
RelayAnswer ChunkRefusal(const char* code, const int status, const uint64_t chunk,
                         const std::optional<uint64_t> need_count = std::nullopt) {
  Object body;
  body.set("chunk", U64Value(chunk));
  if (need_count) {
    body.set("need_count", U64Value(*need_count));
  }
  return StoreRefusal(code, status, std::move(body));
}

std::optional<BlobId> IdIn(const Object& body) {
  return BlobId::Parse(body.getString("blob_id").value_or(""));
}

std::string AccountIn(const Object& body) {
  return body.getString("account_id").value_or("");
}

relay::SignedCallSpec OpenSpec(const char* domain, const bool put) {
  return relay::SignedCallSpec{.domain = domain,
                               .caller_key = "account_id",
                               .bytes = [put](const Object& body, const std::string& audience, const pp::ExtArea& ext) {
                                 const auto id = IdIn(body);
                                 const auto ts = body.getIf<int64_t>("timestamp");
                                 const std::string account = AccountIn(body);
                                 if (!id || !ts || account.empty()) {
                                   return ByteVector{};
                                 }
                                 return ByteVector(put ? BuildStorePutSignBytes(audience, account, *id, *ts, ext)
                                                       : BuildStoreGetSignBytes(audience, account, *id, *ts, ext));
                               }};
}

const relay::SignedCallSpec& PutSpec() {
  static const relay::SignedCallSpec spec = OpenSpec(kRelayStorePutDomain, true);
  return spec;
}

const relay::SignedCallSpec& GetSpec() {
  static const relay::SignedCallSpec spec = OpenSpec(kRelayStoreGetDomain, false);
  return spec;
}

/** The proof's hashes as text, or none when `proof` is not an array of strings. */
std::optional<std::vector<std::string>> ProofText(const Array* proof) {
  if (proof == nullptr) {
    return std::nullopt;
  }
  std::vector<std::string> text;
  for (const Value& element : proof->elements) {
    const auto* hash = std::get_if<std::string>(&element);
    if (hash == nullptr) {
      return std::nullopt;
    }
    text.push_back(*hash);
  }
  return text;
}

/** What the endpoint's transfers share: the gate and the files. */
struct Shared {
  explicit Shared(StoreEndpoint::Deps d)
      : deps(std::move(d)),
        gate(StoreGate::Deps{.db = deps.db,
                             .registrations = deps.registrations,
                             .standing = deps.standing,
                             .audience = deps.audience,
                             .owner = deps.owner,
                             .clock = deps.clock}) {}

  StoreEndpoint::Deps deps;
  StoreGate gate;
  /** The store's own failures, met once per transfer a peer starts: a warning a minute at most. */
  StoreWarningGate failures;
};

/**
 * One transfer: its messages handled in order, one at a time, on the work runner; everything below `Run` is on it.
 * Ended once it sent a refusal naming no chunk (then closed), or its channel closed.
 */
class Transfer : public std::enable_shared_from_this<Transfer> {
public:
  struct Io {
    std::string peer_id;
    bool direct = true;
    std::function<void(std::vector<uint8_t>)> send;
    std::function<void()> close;
    std::function<void(std::function<void()>)> run;
  };

  Transfer(std::shared_ptr<Shared> shared, Io io) : shared_(std::move(shared)), io_(std::move(io)) {}

  /** A message from the client (the io lane). */
  void Take(std::vector<uint8_t> message) {
    {
      const std::lock_guard<std::mutex> lock(mu_);
      if (ended_) {
        return;
      }
      if (waiting_.size() >= kMaxWaiting) {
        overflowed_ = true; // past the window: refused once its turn comes
      } else {
        waiting_.push_back(std::move(message));
      }
      if (running_) {
        return;
      }
      running_ = true;
    }
    auto self = shared_from_this();
    if (io_.run) {
      io_.run([self] { self->Run(); });
    } else {
      Run();
    }
  }

  /** The channel closed (the io lane): nothing more is handled. */
  void Closed() {
    const std::lock_guard<std::mutex> lock(mu_);
    ended_ = true;
    waiting_.clear();
  }

private:
  enum class Phase : uint8_t { kOpen, kPutHead, kPutBytes, kGet };

  void Run() {
    while (true) {
      std::vector<uint8_t> message;
      bool overflowed = false;
      {
        const std::lock_guard<std::mutex> lock(mu_);
        if (ended_ || (waiting_.empty() && !overflowed_)) {
          running_ = false;
          return;
        }
        overflowed = overflowed_;
        if (!overflowed) {
          message = std::move(waiting_.front());
          waiting_.pop_front();
        }
      }
      if (overflowed) {
        End(relay::RelayRefusal("invalid_request", "more chunks in flight than the window allows"));
        continue;
      }
      Handle(message);
    }
  }

  void Handle(const std::vector<uint8_t>& message) {
    switch (phase_) {
      case Phase::kOpen:
        return Open(message);
      case Phase::kPutHead:
        return PutHead(message);
      case Phase::kPutBytes:
        return PutBytes(message);
      case Phase::kGet:
        return GetChunk(message);
    }
  }

  void Send(const RelayAnswer& answer) {
    io_.send(JsonMessage(StoreAnswerFrame(answer.status, answer.code, answer.body)));
  }

  /**
   * A refusal naming no chunk (or a failure): sent, then the channel closed. Logged with its peer (LogId): a refusal
   * of what the peer sent at debug (a peer can cause as many as it likes); the store's own failure (500, or
   * unavailable for its disk) as a warning, the first at once and then a minute apart at most (StoreWarningGate: how
   * often a failure is met is the peers' choice), the rest at debug. The line names the status, the code, an
   * unavailable's reason (one of this endpoint's own words) and a failure's own error text; never a refusal's detail,
   * which may echo what the peer sent.
   */
  void End(const RelayAnswer& answer) {
    const std::string reason =
        answer.code == kStoreUnavailableCode ? answer.body.getString("reason").value_or("") : std::string();
    const bool failed = answer.status == 500;
    const std::string why = failed ? answer.body.getString("error").value_or("") : reason;
    const bool own = failed || (answer.code == kStoreUnavailableCode && reason == "disk");
    StoreWarningGate::Verdict warn;
    if (own) {
      warn = shared_->failures.Take(
          std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
              .count());
    }
    (warn.warn ? Log().warning : Log().debug)
        << "store: a transfer with " << logging::LogId(io_.peer_id) << " ended: " << answer.status
        << (answer.code.empty() ? "" : " " + answer.code) << (why.empty() ? "" : " (" + why + ")")
        << (warn.held == 0 ? "" : "; " + std::to_string(warn.held) + " more since the last warning, at debug");
    Send(answer);
    {
      const std::lock_guard<std::mutex> lock(mu_);
      ended_ = true;
      waiting_.clear();
    }
    io_.close();
  }

  static std::optional<Object> JsonOf(const std::vector<uint8_t>& message) {
    return TryParseObject(std::string(message.begin(), message.end()));
  }

  // The open.

  void Open(const std::vector<uint8_t>& message) {
    const auto frame = JsonOf(message);
    const Object* body = frame ? frame->getObject("body") : nullptr;
    const std::string op = frame ? frame->getString("op").value_or("") : std::string();
    if (body == nullptr || (op != "put" && op != "get")) {
      return End(relay::RelayRefusal("invalid_request", "the first message opens a put or a get"));
    }
    if (op == "put") {
      return OpenPut(*body);
    }
    return OpenGet(*body);
  }

  /** Refuses a relayed link (ST012), after the gate and before the blob (STORE.md § Gates). */
  bool RefusedRelayed() {
    if (io_.direct) {
      return false;
    }
    End(StoreUnavailable("relayed"));
    return true;
  }

  /** The blob's id from the open, or the refusal sent (malformed; a scheme this relay does not know). */
  std::optional<BlobId> OpenId(const Object& body) {
    const auto id = IdIn(body);
    if (!id) {
      End(relay::RelayRefusal("invalid_request", "blob_id is not a blob id"));
      return std::nullopt;
    }
    if (!id->known()) {
      End(relay::RelayRefusal("relay_upgrade_required", "a blob id of a scheme this relay does not know"));
      return std::nullopt;
    }
    return id;
  }

  /** The blob's record, or the refusal sent: withheld (even with its bytes gone), none, or not yet whole for a get. */
  std::optional<BlobRecord> OpenBlob(const BlobId& id, const bool for_get) {
    StoreDb& db = shared_->gate.Db();
    auto withheld = db.IsWithheld(id);
    if (!withheld) {
      End(StoreFailed(withheld.error().message));
      return std::nullopt;
    }
    if (*withheld) {
      End(StoreRefusal(kBlobWithheldCode, 451));
      return std::nullopt;
    }
    auto blob = db.Blob(id);
    if (!blob) {
      End(StoreFailed(blob.error().message));
      return std::nullopt;
    }
    if (!*blob || (for_get && (*blob)->state == StoreState::kPending)) {
      End(StoreRefusal(kBlobNotFoundCode, 404));
      return std::nullopt;
    }
    return **blob;
  }

  void OpenPut(const Object& body) {
    auto checked = shared_->gate.Check(PutSpec(), body);
    if (auto* refused = std::get_if<RelayAnswer>(&checked)) {
      return End(*refused);
    }
    const StoreGate::Caller caller = std::get<StoreGate::Caller>(checked);
    if (caller.InGrace()) {
      return End(StoreRefusal(kReadOnlyCode, 403)); // a put adds (STORE.md § Gates)
    }
    if (RefusedRelayed()) {
      return;
    }
    const auto id = OpenId(body);
    if (!id) {
      return;
    }
    auto holds = shared_->gate.Db().Holds(caller.account, *id);
    if (!holds) {
      return End(StoreFailed(holds.error().message));
    }
    if (!*holds) {
      return End(StoreRefusal(kBlobNotFoundCode, 404)); // a put is by a holder
    }
    const auto blob = OpenBlob(*id, false);
    if (!blob) {
      return;
    }
    id_ = *id;
    byte_length_ = blob->byte_length;
    chunk_count_ = blob->chunk_count;
    Object answer;
    if (blob->state == StoreState::kComplete) {
      answer.set("state", std::string(StoreStateName(StoreState::kComplete)));
    } else {
      answer.set("byte_length", U64Value(blob->byte_length));
      answer.set("chunk_count", U64Value(blob->chunk_count));
      answer.set("need", StoreNeedToJson(StoreDb::NeedOf(*blob, kStoreMaxNeedRanges)));
    }
    phase_ = Phase::kPutHead;
    Send(Ok(std::move(answer)));
  }

  void OpenGet(const Object& body) {
    const bool is_signed = body.entries().contains("signature") || body.entries().contains("account_id");
    if (is_signed) {
      auto checked = shared_->gate.Check(GetSpec(), body);
      if (auto* refused = std::get_if<RelayAnswer>(&checked)) {
        return End(*refused);
      }
      const std::string account = std::get<StoreGate::Caller>(checked).account;
      reader_ = Reader{.kind = shared_->gate.IsOwner(account) ? Reader::Kind::kOwner : Reader::Kind::kAccount,
                       .key = account};
    } else {
      reader_ = Reader{.kind = Reader::Kind::kStranger, .key = io_.peer_id};
    }
    if (RefusedRelayed()) {
      return;
    }
    const auto id = OpenId(body);
    if (!id) {
      return;
    }
    const auto blob = OpenBlob(*id, true);
    if (!blob) {
      return;
    }
    if (!is_signed && !blob->is_public) {
      return End(StoreRefusal(kBlobNotFoundCode, 404)); // one answer: nobody probes for blobs that are not public
    }
    if (!AllowedToRead(0)) {
      return;
    }
    id_ = *id;
    byte_length_ = blob->byte_length;
    chunk_count_ = blob->chunk_count;
    Object answer;
    answer.set("byte_length", U64Value(blob->byte_length));
    answer.set("chunk_count", U64Value(blob->chunk_count));
    phase_ = Phase::kGet;
    Send(Ok(std::move(answer)));
  }

  /** Takes `bytes` from the reader's allowance; false (`read_limit` sent) past it. */
  bool AllowedToRead(const uint64_t bytes) {
    auto taken = shared_->gate.Db().TakeRead(reader_, bytes);
    if (!taken) {
      End(StoreFailed(taken.error().message));
      return false;
    }
    if (*taken) {
      Object body;
      body.set("retry_at", **taken);
      End(StoreRefusal(kReadLimitCode, 429, std::move(body)));
      return false;
    }
    return true;
  }

  // A put's chunks.

  void PutHead(const std::vector<uint8_t>& message) {
    const auto head = JsonOf(message);
    const auto chunk = head ? head->getNonNegInt("chunk") : std::nullopt;
    if (!chunk) {
      return End(relay::RelayRefusal("invalid_request", "a chunk's head names its chunk and proof"));
    }
    chunk_ = *chunk;
    proof_ = ProofText(head->getArray("proof"));
    phase_ = Phase::kPutBytes;
  }

  void PutBytes(const std::vector<uint8_t>& bytes) {
    phase_ = Phase::kPutHead;
    StoreDb& db = shared_->gate.Db();
    auto blob = db.Blob(id_);
    if (!blob) {
      return End(StoreFailed(blob.error().message));
    }
    if (!*blob) {
      return End(StoreRefusal(kBlobNotFoundCode, 404)); // its last hold ended meanwhile
    }
    const BlobRecord& record = **blob;
    if (chunk_ >= record.chunk_count || !proof_) {
      return Send(ChunkRefusal(kBadChunkCode, 400, chunk_, record.NeedCount()));
    }
    if (record.Has(chunk_)) {
      return Send(Taken(record.NeedCount(), record.state == StoreState::kComplete)); // taken, nothing written
    }
    const auto proof = ReadBlobProof(*proof_);
    if (!proof) {
      return Send(ChunkRefusal(kBadChunkCode, 400, chunk_, record.NeedCount()));
    }
    Roe<StoreDb::Landed> landed = Error("not written");
    {
      const std::lock_guard<std::mutex> lock(shared_->deps.files->Writes()); // one writer (BlobFiles::Writes)
      auto checked = shared_->deps.files->PutChecked(id_, record.byte_length, chunk_, bytes, *proof);
      if (!checked) {
        return End(StoreUnavailable("disk")); // a write failed: that put ends
      }
      if (*checked != BlobChunkCheck::kOk) {
        return Send(ChunkRefusal(kBadChunkCode, 400, chunk_, record.NeedCount()));
      }
      landed = db.ChunkLanded(id_, chunk_);
    }
    if (!landed) {
      return End(StoreFailed(landed.error().message));
    }
    Send(Taken(landed->need_count, landed->need_count == 0));
  }

  RelayAnswer Taken(const uint64_t need_count, const bool complete) const {
    Object body;
    body.set("chunk", U64Value(chunk_));
    body.set("need_count", U64Value(need_count));
    if (complete) {
      body.set("state", std::string(StoreStateName(StoreState::kComplete)));
    }
    return Ok(std::move(body));
  }

  // A get's chunks.

  void GetChunk(const std::vector<uint8_t>& message) {
    const auto ask = JsonOf(message);
    const auto chunk = ask ? ask->getNonNegInt("chunk") : std::nullopt;
    if (!chunk) {
      return End(relay::RelayRefusal("invalid_request", "a get asks for a chunk"));
    }
    if (*chunk >= chunk_count_) {
      return Send(ChunkRefusal(kBadChunkCode, 400, *chunk));
    }
    StoreDb& db = shared_->gate.Db();
    auto blob = db.Blob(id_);
    if (!blob) {
      return End(StoreFailed(blob.error().message));
    }
    if (!*blob) {
      return End(StoreRefusal(kBlobNotFoundCode, 404)); // released or expired meanwhile
    }
    if (!(*blob)->Has(*chunk)) {
      return Send(ChunkRefusal(kBlobDamagedCode, 409, *chunk));
    }
    BlobFiles& files = *shared_->deps.files;
    auto read = files.ReadProven(id_, byte_length_, *chunk);
    if (read && read->verdict == BlobFiles::ReadVerdict::kTreeLost) {
      // The kept leaves no longer make the id: rebuilt from the bytes (or the chunks that disagree marked missing),
      // then read once more (DESIGN § 8).
      if (auto tree = StoreScrubber::CheckTree(db, files, **blob); !tree) {
        return End(StoreFailed(tree.error().message));
      }
      read = files.ReadProven(id_, byte_length_, *chunk);
    }
    if (!read || read->verdict != BlobFiles::ReadVerdict::kOk) {
      // Lost: its bytes don't make the kept leaf, or can't be read. Marked missing, so its holders see the blob
      // damaged and repair it; the reader goes to another copy, and the other chunks are still served.
      if (!read || read->verdict == BlobFiles::ReadVerdict::kChunkLost) {
        if (auto lost = StoreScrubber::ConfirmLost(db, files, id_, byte_length_, *chunk); !lost) {
          return End(StoreFailed(lost.error().message));
        } else if (!*lost) {
          read = files.ReadProven(id_, byte_length_, *chunk); // a put repaired it meanwhile
        }
      }
      if (!read || read->verdict != BlobFiles::ReadVerdict::kOk) {
        return Send(ChunkRefusal(kBlobDamagedCode, 409, *chunk));
      }
    }
    if (!AllowedToRead(read->chunk.bytes.size())) {
      return;
    }
    io_.send(JsonMessage(StoreAnswerFrame(200, "", StoreChunkHeader(*chunk, read->chunk.path))));
    io_.send(std::move(read->chunk.bytes));
  }

  std::shared_ptr<Shared> shared_;
  Io io_;

  std::mutex mu_;
  std::deque<std::vector<uint8_t>> waiting_;
  bool running_ = false;
  bool ended_ = false;
  bool overflowed_ = false;

  // The runner's.
  Phase phase_ = Phase::kOpen;
  BlobId id_;
  uint64_t byte_length_ = 0;
  uint64_t chunk_count_ = 0;
  Reader reader_;
  uint64_t chunk_ = 0;
  std::optional<std::vector<std::string>> proof_;
};

} // namespace

struct StoreEndpoint::State {
  std::shared_ptr<Shared> shared;

  /** Start and Stop one at a time. Taken before `mu` and never on the io lane, so serving can begin and end outside
   * `mu`: Accept takes `mu` under the lane's lock, and Serve and StopServing take that lock. */
  std::mutex start_stop_mu;
  mutable std::mutex mu;
  std::optional<pp::amp::AmpGuest> guest;
  std::shared_ptr<pp::amp::ProtocolPort> port;
  std::function<void(std::function<void()>)> run;
  bool serving = false;
  struct Open {
    std::shared_ptr<pp::amp::ChannelSession> session;
    std::shared_ptr<Transfer> transfer;
    std::string peer_id;
  };
  std::map<pp::amp::ChannelSession*, Open> open;

  size_t OpenOf(const std::string& peer_id) const {
    size_t n = 0;
    for (const auto& [session, entry] : open) {
      n += entry.peer_id == peer_id ? 1 : 0;
    }
    return n;
  }

  /** A channel a peer opened (the io lane): bound to a transfer, or turned away past the caps. */
  void Accept(const std::shared_ptr<State>& self, pp::amp::PortChannel channel) {
    const std::shared_ptr<pp::amp::ChannelSession> session = channel.session;
    if (!session) {
      return;
    }
    std::optional<pp::amp::AmpGuest> lane;
    std::function<void(std::function<void()>)> run_work;
    const char* turned_away = nullptr;
    {
      const std::lock_guard<std::mutex> lock(mu);
      if (!serving) {
        turned_away = "not serving";
      } else if (open.size() >= kMaxTransfers) {
        turned_away = "at the endpoint's transfer cap";
      } else if (OpenOf(channel.peer_id) >= kMaxTransfersPerPeer) {
        turned_away = "at the peer's transfer cap";
      } else {
        lane = guest;
        run_work = run;
      }
    }
    if (turned_away != nullptr) {
      // Reset, no answer: the peer sees its channel end (a peer can open as many as it likes, so debug).
      Log().debug << "store: a channel from " << logging::LogId(channel.peer_id) << " turned away: " << turned_away;
      session->Reset();
      return;
    }
    const bool direct = shared->deps.direct ? shared->deps.direct(channel.link) : DirectLink(*lane, channel.link);
    const std::weak_ptr<pp::amp::ChannelSession> weak_session = session;
    Transfer::Io io{.peer_id = channel.peer_id,
                    .direct = direct,
                    .send =
                        [lane = *lane, weak_session](std::vector<uint8_t> message) {
                          lane.PostToIo([weak_session, message = std::move(message)]() mutable {
                            if (auto s = weak_session.lock()) {
                              (void)s->Send(std::move(message));
                            }
                          });
                        },
                    .close =
                        [lane = *lane, weak_session] {
                          lane.PostToIo([weak_session] {
                            if (auto s = weak_session.lock()) {
                              s->Close();
                            }
                          });
                        },
                    .run = run_work};
    auto transfer = std::make_shared<Transfer>(shared, std::move(io));
    {
      const std::lock_guard<std::mutex> lock(mu);
      open[session.get()] = Open{session, transfer, channel.peer_id};
    }
    const std::weak_ptr<Transfer> weak_transfer = transfer;
    const std::weak_ptr<State> weak_state = self;
    session->SetFrameHandler([weak_transfer](Roe<std::vector<uint8_t>> body) {
      if (!body) {
        return false;
      }
      if (auto t = weak_transfer.lock()) {
        t->Take(std::move(*body));
      }
      return true;
    });
    pp::amp::ChannelSession* key = session.get();
    session->SetClosedCallback(
        [weak_state, weak_transfer, key, peer = channel.peer_id](const pp::amp::ChannelEnd& end) {
          // An end neither side closed (a reset, the read timeout, the link dropping): the endpoint sent no answer for it.
          if (end.reason != pp::amp::ChannelEndReason::Closed && end.reason != pp::amp::ChannelEndReason::PeerClosed) {
            Log().debug << "store: a transfer with " << logging::LogId(peer) << " ended by its channel: " << end.text;
          }
          if (auto t = weak_transfer.lock()) {
            t->Closed();
          }
          if (auto state = weak_state.lock()) {
            const std::lock_guard<std::mutex> lock(state->mu);
            state->open.erase(key);
          }
        });
  }
};

StoreEndpoint::StoreEndpoint(Deps deps) : state_(std::make_shared<State>()) {
  state_->shared = std::make_shared<Shared>(std::move(deps));
}

StoreEndpoint::~StoreEndpoint() {
  Stop();
}

pp::amp::ChannelPolicy StoreEndpoint::Policy() {
  pp::amp::ChannelPolicy policy = pp::amp::MakeBulkChannelPolicy();
  policy.read_once = false;
  policy.read_timeout = kStoreMessageTimeout;
  return policy;
}

bool StoreEndpoint::DirectLink(const pp::amp::AmpGuest& guest, const pp::amp::LinkHandle link) {
  const auto snapshot = guest.SnapshotOf(link);
  return snapshot && snapshot->transport != pp::amp::TransportClass::Carrier &&
         snapshot->path_kind != pp::amp::LinkPathKind::Carrier;
}

Roe<void> StoreEndpoint::Start(pp::amp::AmpGuest guest, std::function<void(std::function<void()>)> run_work) {
  const std::lock_guard<std::mutex> start_stop(state_->start_stop_mu);
  if (Serving()) {
    return Error("store endpoint already serving");
  }
  auto port = guest.Port(std::string(kRelayStoreProtocol), Policy());
  if (!port) {
    return Error("store endpoint: no port for " + std::string(kRelayStoreProtocol));
  }
  { // serving before the port serves: the first channel in is taken
    const std::lock_guard<std::mutex> lock(state_->mu);
    state_->guest = std::move(guest);
    state_->port = port;
    state_->run = std::move(run_work);
    state_->serving = true;
  }
  const std::weak_ptr<State> weak_state = state_;
  const bool served = port->Serve([weak_state](pp::amp::PortChannel channel) {
    if (auto state = weak_state.lock()) {
      state->Accept(state, std::move(channel));
    } else if (channel.session) {
      channel.session->Reset();
    }
  });
  if (!served) {
    const std::lock_guard<std::mutex> lock(state_->mu);
    state_->serving = false;
    state_->port.reset();
    state_->guest.reset();
    state_->run = nullptr;
    return Error("store endpoint: another port serves " + std::string(kRelayStoreProtocol));
  }
  return {};
}

void StoreEndpoint::Stop() {
  const std::lock_guard<std::mutex> start_stop(state_->start_stop_mu);
  std::shared_ptr<pp::amp::ProtocolPort> port;
  std::optional<pp::amp::AmpGuest> guest;
  std::vector<std::shared_ptr<pp::amp::ChannelSession>> sessions;
  {
    const std::lock_guard<std::mutex> lock(state_->mu);
    if (!state_->serving) {
      return;
    }
    state_->serving = false;
    port = std::move(state_->port);
    guest = state_->guest;
    for (auto& [key, entry] : state_->open) {
      entry.transfer->Closed();
      sessions.push_back(entry.session);
    }
  }
  if (port) {
    port->StopServing();
  }
  if (guest && !sessions.empty()) {
    guest->PostToIo([sessions = std::move(sessions)] {
      for (const auto& session : sessions) {
        session->Close();
      }
    });
  }
}

bool StoreEndpoint::Serving() const {
  const std::lock_guard<std::mutex> lock(state_->mu);
  return state_->serving;
}

size_t StoreEndpoint::Transfers() const {
  const std::lock_guard<std::mutex> lock(state_->mu);
  return state_->open.size();
}

} // namespace pp::node::store
