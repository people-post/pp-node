// The store's bytes on /pp/relay-store/1.0.0 (pp-specs contracts/relay/STORE.md § The bytes; projects/store step 4)
// over an in-memory mesh: core's client and a client speaking by hand against the endpoint. Chunks out of order, a bad
// chunk refused and the channel kept, a resume from `need`, a second holder, a get with proofs checked, the gates (a
// relayed link, a stranger on a blob only accounts read, withheld), the read allowance and the read timeout.
#include "node/store/StoreEndpoint.h"

#include "common/ValueJson.h"
#include "common/metrics/MetricsRegistry.h"
#include "core/crypto/CryptoUtil.h"
#include "core/crypto/MlDsa.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RelayAudience.h"
#include "core/net/RelayStoreSignPayload.h"
#include "core/net/RelayStoreTransfer.h"
#include "mesh/host/MeshHost.h"
#include "mesh/testing/host_testing.h"
#include "mesh/testing/mesh_test_harness.h"

#include "amp/L3/ChannelSession.h"
#include "amp/link/ProtocolPort.h"

#include <gtest/gtest.h>
#include <sodium.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "node/Names.h"

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;
using namespace pp::node;
namespace fs = std::filesystem;

namespace {

constexpr int64_t kDay = 24LL * 3600 * 1000;
constexpr uint64_t kMiB = 1024 * 1024;

struct Account {
  core::MlDsaKeyPair keys;
  std::string public_key;
  std::string id;
  explicit Account(const uint8_t seed) {
    keys = MlDsa::GenerateKeyPairFromSeed(core::ByteVector(crypto::kMlDsa65SeedBytes, seed)).value();
    public_key = Base64Encode(TypedSigningPublicKey(keys.public_key).value());
    id = AccountIdFromMlDsaPublicKey(keys.public_key).value();
  }
  std::string Sign(const std::vector<uint8_t>& bytes) const {
    return Base64Encode(SignTyped(keys.secret_key, core::ByteVector(bytes.begin(), bytes.end())).value());
  }
  /** A bare ML-DSA-65 signature, as an app's signer gives core's client (which types it). */
  std::string SignBare(const std::vector<uint8_t>& bytes) const {
    const core::ByteVector typed = SignTyped(keys.secret_key, core::ByteVector(bytes.begin(), bytes.end())).value();
    return Base64Encode(core::ByteVector(typed.begin() + 1, typed.end()));
  }
};

/** Byte k of a test blob is k mod 251 plus `salt` (pp-specs' vectors' rule when salt is 0). */
std::vector<uint8_t> BlobBytes(const uint64_t length, const uint8_t salt = 0) {
  std::vector<uint8_t> bytes(length);
  for (uint64_t k = 0; k < length; ++k) {
    bytes[k] = static_cast<uint8_t>(k % 251 + salt);
  }
  return bytes;
}

BlobTree TreeOf(const std::vector<uint8_t>& bytes) {
  BlobIdBuilder builder;
  builder.Update(bytes);
  return builder.Finish();
}

std::vector<uint8_t> ChunkOf(const std::vector<uint8_t>& bytes, const uint64_t index) {
  const uint64_t from = index * kBlobChunkBytes;
  const uint64_t size = BlobChunkSize(bytes.size(), index);
  return {bytes.begin() + static_cast<std::ptrdiff_t>(from), bytes.begin() + static_cast<std::ptrdiff_t>(from + size)};
}

class MemorySource : public IStoreChunkSource {
public:
  explicit MemorySource(const std::vector<uint8_t>& bytes) : bytes_(bytes) {}
  Roe<std::vector<uint8_t>> ReadChunk(const uint64_t index, uint64_t) override { return ChunkOf(bytes_, index); }

private:
  const std::vector<uint8_t>& bytes_;
};

class MemorySink : public IStoreChunkSink {
public:
  Roe<void> Prepare(const uint64_t byte_length) override {
    bytes.resize(byte_length);
    return {};
  }
  Roe<void> WriteChunk(const uint64_t index, const std::span<const uint8_t> chunk) override {
    std::copy(chunk.begin(), chunk.end(), bytes.begin() + static_cast<std::ptrdiff_t>(index * kBlobChunkBytes));
    return {};
  }
  std::vector<uint8_t> bytes;
};

/**
 * A client's channel on the harness's node A: messages arrive on A's io lane (the test's pump), a client thread waits
 * for them in real time. Its state is shared with the handlers, which may outlive it.
 */
class HarnessChannel : public IStoreChannel {
public:
  explicit HarnessChannel(pp::amp::AmpRuntime& runtime) : runtime_(runtime), state_(std::make_shared<State>()) {}
  ~HarnessChannel() override { Close(); }

  Roe<void> Send(const std::span<const uint8_t> message) override {
    std::shared_ptr<pp::amp::ChannelSession> session;
    {
      const std::lock_guard<std::mutex> lock(state_->mu);
      if (state_->closed || !state_->session) {
        return Error("the channel is closed");
      }
      session = state_->session;
    }
    const std::weak_ptr<State> weak = state_;
    runtime_.PostToIo([weak, session, bytes = std::vector<uint8_t>(message.begin(), message.end())]() mutable {
      if (auto sent = session->Send(std::move(bytes)); !sent) {
        // A failed write closes the session (Amp): the close that follows says why.
        if (auto state = weak.lock()) {
          const std::lock_guard<std::mutex> lock(state->mu);
          state->why = "a send failed: " + sent.error().message;
        }
      }
    });
    return {};
  }
  Roe<std::vector<uint8_t>> Receive(const std::chrono::milliseconds timeout) override {
    std::unique_lock<std::mutex> lock(state_->mu);
    if (!state_->cv.wait_for(lock, timeout, [&] { return !state_->inbox.empty() || state_->closed; })) {
      return Error("timed out");
    }
    if (state_->inbox.empty()) {
      return Error("the channel closed (" + (state_->why.empty() ? std::string("no reason given") : state_->why) + ")");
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

  /** Opens it on `port` to `peer`; false (and why) when it did not open within the wait. */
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
    handlers.on_closed = [weak](const pp::amp::ChannelEnd& end) {
      if (auto state = weak.lock()) {
        const std::lock_guard<std::mutex> lock(state->mu);
        state->closed = true;
        if (state->why.empty()) {
          // How it ended (Amp's ChannelEndReason, by number): closed by the peer, a read timeout, the link dropping.
          state->why = std::string(end.text) + " (reason " + std::to_string(static_cast<int>(end.reason)) + ")";
        }
        state->cv.notify_all();
      }
    };
    runtime_.PostToIo([weak, port, peer, handlers = std::move(handlers)]() mutable {
      port->Open(peer, std::chrono::milliseconds{5000}, std::move(handlers), [weak](pp::amp::PortOpenRoe opened) {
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
    state_->cv.wait_for(lock, std::chrono::seconds{20}, [&] { return state_->answered; });
    return state_->session != nullptr && !state_->closed;
  }

  bool Closed() const {
    const std::lock_guard<std::mutex> lock(state_->mu);
    return state_->closed;
  }
  std::string Why() const {
    const std::lock_guard<std::mutex> lock(state_->mu);
    return state_->why;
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

class HarnessOpener : public IStoreChannelOpener {
public:
  HarnessOpener(pp::amp::AmpRuntime& runtime, std::shared_ptr<pp::amp::ProtocolPort> port)
      : runtime_(runtime), port_(std::move(port)) {}
  Roe<StoreChannelOpened> Open() override {
    auto channel = std::make_unique<HarnessChannel>(runtime_);
    if (!channel->Open(port_, "relay")) {
      return Error("the channel did not open: " + channel->Why());
    }
    return StoreChannelOpened{.channel = std::move(channel)};
  }

private:
  pp::amp::AmpRuntime& runtime_;
  std::shared_ptr<pp::amp::ProtocolPort> port_;
};

/** A few threads taking tasks in turn: a host's workers, for the endpoint's handling. */
class Workers {
public:
  explicit Workers(const size_t n) {
    for (size_t i = 0; i < n; ++i) {
      threads_.emplace_back([this] {
        while (true) {
          std::function<void()> task;
          {
            std::unique_lock<std::mutex> lock(mu_);
            cv_.wait(lock, [&] { return stop_ || !tasks_.empty(); });
            if (tasks_.empty()) {
              return;
            }
            task = std::move(tasks_.front());
            tasks_.pop_front();
          }
          task();
        }
      });
    }
  }
  ~Workers() {
    {
      const std::lock_guard<std::mutex> lock(mu_);
      stop_ = true;
    }
    cv_.notify_all();
    for (std::thread& thread : threads_) {
      thread.join();
    }
  }
  void Post(std::function<void()> task) {
    {
      const std::lock_guard<std::mutex> lock(mu_);
      tasks_.push_back(std::move(task));
    }
    cv_.notify_one();
  }

private:
  std::mutex mu_;
  std::condition_variable cv_;
  std::deque<std::function<void()>> tasks_;
  std::vector<std::thread> threads_;
  bool stop_ = false;
};

class StoreEndpointTest : public ::testing::Test {
protected:
  void SetUp() override {
    ASSERT_GE(sodium_init(), 0);
    dir_ = fs::temp_directory_path() /
           ("pp-store-endpoint-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    auto registrations = relay::RegistrationStore::Open((dir_ / "relay").string(), [this] { return now_.load(); });
    ASSERT_TRUE(registrations);
    registration_store_ = std::shared_ptr<relay::RegistrationStore>(std::move(*registrations));
    for (const Account* account : {&alice_, &bob_, &carol_}) {
      Registered(*account);
    }
    Open(store::StoreLimits{});
    auto files = store::BlobFiles::Open((dir_ / "blobs").string());
    ASSERT_TRUE(files);
    files_ = std::shared_ptr<store::BlobFiles>(std::move(*files));

    auto created = mesh::test::AmpMeshHarness::Create();
    ASSERT_TRUE(static_cast<bool>(created));
    h_ = std::move(*created);
    ASSERT_TRUE(static_cast<bool>(mesh::test::AttachAmpStack(host_b_, std::move(h_->stack_b), h_->ma_b)));
    ASSERT_TRUE(static_cast<bool>(h_->runtime_a->RegisterEndpoint("relay", h_->ma_b)));
    port_a_ = h_->runtime_a->Port(std::string(kRelayStoreProtocol), store::StoreEndpoint::Policy());
    ASSERT_NE(port_a_, nullptr);
    Serve();
  }
  void TearDown() override {
    if (endpoint_) {
      endpoint_->Stop();
    }
    h_->PumpUntil([] { return false; }, 50);
    endpoint_.reset();
    port_a_.reset();
    host_b_.Stop();
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  void Open(const store::StoreLimits& limits) {
    db_.reset();
    store::StoreDb::Options options;
    options.limits = limits;
    options.clock = [this] { return now_.load(); };
    auto db = store::StoreDb::Open((dir_ / "store").string(), std::move(options));
    ASSERT_TRUE(db) << db.error().message;
    db_ = std::shared_ptr<store::StoreDb>(std::move(*db));
  }

  void Serve(std::function<void(std::function<void()>)> run_work = {}) {
    if (endpoint_) {
      endpoint_->Stop();
      h_->PumpUntil([] { return false; }, 20);
    }
    endpoint_ = Endpoint();
    ASSERT_TRUE(static_cast<bool>(endpoint_->Start(*host_b_.AmpGuest(), std::move(run_work))));
  }

  /** An endpoint on the relay's stores, not started. */
  std::unique_ptr<store::StoreEndpoint> Endpoint() {
    relay::RelayRegistrations registrations(
        registration_store_, relay::RelayRegistrations::Options{.audience = h_->peer_id_b,
                                                                .relay_id = "relay:x",
                                                                .owner = std::nullopt,
                                                                .clock = [this] { return now_.load(); }});
    return std::make_unique<store::StoreEndpoint>(store::StoreEndpoint::Deps{
        .db = db_,
        .files = files_,
        .registrations = registrations,
        .standing = [](const std::string&) { return relay::RelayStanding::kActive; },
        .audience = h_->peer_id_b,
        .owner = std::nullopt,
        .direct =
            [this](pp::amp::LinkHandle link) {
              return !relayed_ && store::StoreEndpoint::DirectLink(*host_b_.AmpGuest(), link);
            },
        .clock = [this] { return now_.load(); }});
  }

  void Registered(const Account& account) {
    relay::Registration r;
    r.account_id = account.id;
    r.registration_id = "reg-" + account.id;
    r.public_key = account.public_key;
    r.kem_public_key = "k";
    r.registered_at_ms = now_;
    r.expires_at_ms = now_ + 90 * kDay;
    ASSERT_TRUE(registration_store_->PutRegistration(r));
  }

  void Hold(const Account& who, const BlobTree& tree, StoreRead read = StoreRead::kAccounts) {
    store::HoldAsk ask;
    ask.account_id = who.id;
    ask.blob_id = tree.id();
    ask.byte_length = tree.byte_length();
    ask.until = now_ + kDay;
    ask.read = read;
    ask.anyone_allowed = true;
    auto held = db_->Hold(ask);
    ASSERT_TRUE(held);
    ASSERT_EQ(held->refusal, store::HoldRefusal::kNone);
  }

  Object Open(const std::string& op, const Account* who, const BlobId& id) {
    Object body;
    body.set("blob_id", id.ToString());
    if (who != nullptr) {
      const auto bytes = op == "put" ? BuildStorePutSignBytes(h_->peer_id_b, who->id, id, now_)
                                     : BuildStoreGetSignBytes(h_->peer_id_b, who->id, id, now_);
      body.set("account_id", who->id);
      body.set("sign_version", int64_t{4});
      body.set("audience", h_->peer_id_b);
      body.set("timestamp", now_.load());
      body.set("signature", who->Sign(bytes));
    }
    return StoreOpenFrame(op, body);
  }

  RelayStoreTransfer Client(const Account& who) {
    const Account* account = &who;
    return RelayStoreTransfer(
        std::make_shared<HarnessOpener>(*h_->runtime_a, port_a_), std::make_shared<FixedRelayAudience>(h_->peer_id_b),
        who.id, [account](const std::vector<uint8_t>& bytes) -> Roe<std::string> { return account->SignBare(bytes); });
  }

  /** Runs `client` on a thread while the mesh is pumped, paced so that Amp's clock doesn't outrun the client. */
  void WhilePumping(const std::function<void()>& client) {
    std::atomic<bool> done{false};
    std::thread thread([&] {
      client();
      done = true;
    });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{120};
    while (!done && std::chrono::steady_clock::now() < deadline) {
      h_->PumpBoth();
      std::this_thread::sleep_for(std::chrono::microseconds{200});
    }
    thread.join();
  }

  struct Answer {
    int64_t status = 0;
    std::string code;
    Object body;
  };
  static std::optional<Answer> AnswerOf(const Roe<std::vector<uint8_t>>& message) {
    if (!message) {
      return std::nullopt;
    }
    const auto frame = TryParseObject(std::string(message->begin(), message->end()));
    if (!frame || frame->getObject("body") == nullptr) {
      return std::nullopt;
    }
    return Answer{frame->getIf<int64_t>("status").value_or(0), frame->getString("code").value_or(""),
                  *frame->getObject("body")};
  }
  static std::vector<uint8_t> Json(const Object& object) {
    const std::string text = DumpJson(object);
    return {text.begin(), text.end()};
  }
  /** Sends chunk `k` of `bytes` (or `instead`) with its proof from `tree`. */
  static void SendChunk(HarnessChannel& channel, const BlobTree& tree, const std::vector<uint8_t>& bytes,
                        const uint64_t k, const std::optional<std::vector<uint8_t>>& instead = std::nullopt) {
    ASSERT_TRUE(channel.Send(Json(StoreChunkHeader(k, tree.ProofOf(k)))));
    ASSERT_TRUE(channel.Send(instead ? *instead : ChunkOf(bytes, k)));
  }

  fs::path dir_;
  std::atomic<int64_t> now_{1796169600000};
  std::atomic<bool> relayed_{false};
  Account alice_{2};
  Account bob_{3};
  Account carol_{4};
  std::shared_ptr<relay::RegistrationStore> registration_store_;
  std::shared_ptr<store::StoreDb> db_;
  std::shared_ptr<store::BlobFiles> files_;
  std::unique_ptr<mesh::test::AmpMeshHarness> h_;
  MetricsRegistry metrics_;
  mesh::MeshHost host_b_{mesh::MeshExecutors{}, metrics_};
  std::shared_ptr<pp::amp::ProtocolPort> port_a_;
  std::unique_ptr<store::StoreEndpoint> endpoint_;
};

// PHASES step 4: a blob put out of order, a bad chunk refused with the channel kept, and the blob read back.
TEST_F(StoreEndpointTest, AChunkAtATimeInAnyOrderThenReadBack) {
  const auto bytes = BlobBytes(2 * kMiB + 1000); // three chunks, the last short
  const BlobTree tree = TreeOf(bytes);
  Hold(alice_, tree);

  WhilePumping([&] {
    HarnessChannel channel(*h_->runtime_a);
    ASSERT_TRUE(channel.Open(port_a_, "relay")) << channel.Why();
    ASSERT_TRUE(channel.Send(Json(Open("put", &alice_, tree.id()))));
    auto opened = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(opened);
    ASSERT_EQ(opened->status, 200) << opened->code;
    EXPECT_EQ(opened->body.getNonNegInt("chunk_count"), std::optional<uint64_t>(3));
    ASSERT_NE(opened->body.getArray("need"), nullptr);

    SendChunk(channel, tree, bytes, 2);
    auto answer = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->status, 200);
    EXPECT_EQ(answer->body.getNonNegInt("chunk"), std::optional<uint64_t>(2));
    EXPECT_EQ(answer->body.getNonNegInt("need_count"), std::optional<uint64_t>(2));

    // Chunk 0 with chunk 1's bytes: refused, nothing written, the channel kept.
    SendChunk(channel, tree, bytes, 0, ChunkOf(bytes, 1));
    answer = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->status, 400);
    EXPECT_EQ(answer->code, "bad_chunk");
    EXPECT_EQ(answer->body.getNonNegInt("chunk"), std::optional<uint64_t>(0));
    EXPECT_EQ(answer->body.getNonNegInt("need_count"), std::optional<uint64_t>(2));

    SendChunk(channel, tree, bytes, 0);
    answer = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->body.getNonNegInt("need_count"), std::optional<uint64_t>(1));
    SendChunk(channel, tree, bytes, 0); // again: taken, without a write
    answer = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->status, 200);
    EXPECT_EQ(answer->body.getNonNegInt("need_count"), std::optional<uint64_t>(1));

    SendChunk(channel, tree, bytes, 1);
    answer = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(answer);
    EXPECT_EQ(answer->body.getNonNegInt("need_count"), std::optional<uint64_t>(0));
    EXPECT_EQ(answer->body.getString("state"), std::optional<std::string>("complete"));
    channel.Close();
  });

  auto blob = db_->Blob(tree.id());
  ASSERT_TRUE(blob && *blob);
  EXPECT_EQ((*blob)->state, StoreState::kComplete);

  MemorySink sink;
  Roe<StoreGetResult> got = Error("not run");
  WhilePumping([&] { got = Client(bob_).Get(tree.id(), sink, true, now_); });
  ASSERT_TRUE(got) << got.error().message;
  EXPECT_TRUE(got->outcome.ok());
  EXPECT_TRUE(got->complete());
  EXPECT_EQ(sink.bytes, bytes) << "a reader need not hold it: an id is given to those meant to read";
}

TEST_F(StoreEndpointTest, AnUploadResumesFromNeedAndASecondHolderFindsItComplete) {
  const auto bytes = BlobBytes(2 * kMiB + 1, 7);
  const BlobTree tree = TreeOf(bytes);
  Hold(alice_, tree);
  Hold(bob_, tree);

  WhilePumping([&] { // one chunk, then the link breaks
    HarnessChannel channel(*h_->runtime_a);
    ASSERT_TRUE(channel.Open(port_a_, "relay")) << channel.Why();
    ASSERT_TRUE(channel.Send(Json(Open("put", &alice_, tree.id()))));
    ASSERT_TRUE(AnswerOf(channel.Receive(std::chrono::seconds{8})));
    SendChunk(channel, tree, bytes, 1);
    ASSERT_TRUE(AnswerOf(channel.Receive(std::chrono::seconds{8})));
  });

  MemorySource source(bytes);
  Roe<StorePutResult> put = Error("not run");
  WhilePumping([&] { put = Client(bob_).Put(tree, source, now_); });
  ASSERT_TRUE(put) << put.error().message;
  EXPECT_TRUE(put->outcome.ok());
  EXPECT_TRUE(put->complete);

  WhilePumping([&] { put = Client(alice_).Put(tree, source, now_); });
  ASSERT_TRUE(put) << put.error().message;
  EXPECT_TRUE(put->complete) << "the open answers complete: nothing to send";
}

// A start that finds the protocol served by another port fails and leaves its endpoint stopped, able to start once
// the protocol is free; the endpoint that serves goes on serving.
TEST_F(StoreEndpointTest, AStartThatFindsTheProtocolServedLeavesItsEndpointStopped) {
  const auto second = Endpoint();
  const Roe<void> refused = second->Start(*host_b_.AmpGuest(), {});
  ASSERT_FALSE(refused);
  EXPECT_NE(refused.error().message.find("another port serves"), std::string::npos) << refused.error().message;
  EXPECT_FALSE(second->Serving());
  EXPECT_TRUE(endpoint_->Serving());

  endpoint_->Stop();
  ASSERT_TRUE(static_cast<bool>(second->Start(*host_b_.AmpGuest(), {})));
  EXPECT_TRUE(second->Serving());
  EXPECT_FALSE(second->Start(*host_b_.AmpGuest(), {})) << "a second start of a serving endpoint";

  const auto bytes = BlobBytes(kMiB + 5, 21);
  const BlobTree tree = TreeOf(bytes);
  Hold(alice_, tree);
  MemorySource source(bytes);
  Roe<StorePutResult> put = Error("not run");
  WhilePumping([&] { put = Client(alice_).Put(tree, source, now_); });
  ASSERT_TRUE(put) << put.error().message;
  EXPECT_TRUE(put->complete);
  second->Stop();
  EXPECT_FALSE(second->Serving());
}

// Any holder, any time (STORE.md § Putting): two holders put one blob at once, the endpoint on a host's workers.
TEST_F(StoreEndpointTest, TwoHoldersPutOneBlobAtOnce) {
  Workers workers(3);
  Serve([&workers](std::function<void()> task) { workers.Post(std::move(task)); });
  const auto bytes = BlobBytes(4 * kMiB - 3, 11);
  const BlobTree tree = TreeOf(bytes);
  Hold(alice_, tree);
  Hold(bob_, tree);
  MemorySource source(bytes);
  Roe<StorePutResult> by_alice = Error("not run");
  Roe<StorePutResult> by_bob = Error("not run");
  WhilePumping([&] {
    std::thread alice([&] { by_alice = Client(alice_).Put(tree, source, now_); });
    by_bob = Client(bob_).Put(tree, source, now_);
    alice.join();
  });
  ASSERT_TRUE(by_alice) << by_alice.error().message;
  ASSERT_TRUE(by_bob) << by_bob.error().message;
  EXPECT_TRUE(by_alice->complete);
  EXPECT_TRUE(by_bob->complete);

  MemorySink sink;
  Roe<StoreGetResult> got = Error("not run");
  WhilePumping([&] { got = Client(carol_).Get(tree.id(), sink, true, now_); });
  ASSERT_TRUE(got) << got.error().message;
  EXPECT_TRUE(got->complete());
  EXPECT_EQ(sink.bytes, bytes);
  endpoint_->Stop(); // before the workers go
  h_->PumpUntil([&] { return endpoint_->Transfers() == 0; }, 200);
}

// STORE.md § Keeping the bytes true: a chunk flipped on disk is found on a read and refused alone (the others are
// served), the blob is damaged to its holders, and a holder's put repairs it.
TEST_F(StoreEndpointTest, AFlippedChunkIsFoundOnReadToldAndRepaired) {
  const auto bytes = BlobBytes(2 * kMiB + 77, 13);
  const BlobTree tree = TreeOf(bytes);
  Hold(alice_, tree);
  MemorySource source(bytes);
  Roe<StorePutResult> put = Error("not run");
  WhilePumping([&] { put = Client(alice_).Put(tree, source, now_); });
  ASSERT_TRUE(put && put->complete);

  { // a disk's flip in chunk 1
    const std::string text = tree.id().ToString().substr(kBlobIdPrefix.size());
    const fs::path path = fs::path(files_->Dir()) / text.substr(0, 2) / (text + ".data");
    std::FILE* f = std::fopen(path.string().c_str(), "r+b");
    ASSERT_NE(f, nullptr);
    ASSERT_EQ(std::fseek(f, static_cast<long>(kBlobChunkBytes + 3), SEEK_SET), 0);
    std::fputc(0xff, f);
    std::fclose(f);
  }

  MemorySink sink;
  Roe<StoreGetResult> got = Error("not run");
  WhilePumping([&] { got = Client(bob_).Get(tree.id(), sink, true, now_); });
  ASSERT_TRUE(got) << got.error().message;
  EXPECT_EQ(got->outcome.code, StoreCode::kBlobDamaged);
  EXPECT_EQ(got->outcome.chunk, std::optional<uint64_t>(1));
  EXPECT_EQ(got->have, (std::vector<bool>{true, false, true})) << "the other chunks are still served";
  auto blob = db_->Blob(tree.id());
  ASSERT_TRUE(blob && *blob);
  EXPECT_EQ((*blob)->state, StoreState::kDamaged);

  WhilePumping([&] { put = Client(alice_).Put(tree, source, now_); });
  ASSERT_TRUE(put) << put.error().message;
  EXPECT_TRUE(put->complete);

  StoreGetOptions resume;
  resume.have = got->have;
  WhilePumping([&] { got = Client(bob_).Get(tree.id(), sink, true, now_, resume); });
  ASSERT_TRUE(got) << got.error().message;
  EXPECT_TRUE(got->complete());
  EXPECT_EQ(sink.bytes, bytes);
}

// STORE.md § Gates and § Only on a direct link.
TEST_F(StoreEndpointTest, TheGates) {
  const auto bytes = BlobBytes(1000);
  const BlobTree tree = TreeOf(bytes);
  Hold(alice_, tree);
  MemorySource source(bytes);
  Roe<StorePutResult> put = Error("not run");

  // A put is by a holder.
  WhilePumping([&] { put = Client(carol_).Put(tree, source, now_); });
  ASSERT_TRUE(put);
  EXPECT_EQ(put->outcome.code, StoreCode::kBlobNotFound);

  // Nothing moves on a relayed link: refused after the signature and the standing, before the blob.
  relayed_ = true;
  WhilePumping([&] { put = Client(alice_).Put(tree, source, now_); });
  ASSERT_TRUE(put);
  EXPECT_EQ(put->outcome.code, StoreCode::kStoreUnavailable);
  EXPECT_EQ(put->outcome.reason, StoreUnavailableReason::kRelayed);
  relayed_ = false;

  WhilePumping([&] { put = Client(alice_).Put(tree, source, now_); });
  ASSERT_TRUE(put) << put.error().message;
  ASSERT_TRUE(put->complete);

  // The unsigned open reads only what anyone may: one answer for every blob it can't have.
  MemorySink sink;
  Roe<StoreGetResult> got = Error("not run");
  WhilePumping([&] { got = Client(alice_).Get(tree.id(), sink, false, now_); });
  ASSERT_TRUE(got);
  EXPECT_EQ(got->outcome.code, StoreCode::kBlobNotFound);
  WhilePumping([&] { got = Client(alice_).Get(TreeOf(BlobBytes(5)).id(), sink, true, now_); });
  ASSERT_TRUE(got);
  EXPECT_EQ(got->outcome.code, StoreCode::kBlobNotFound);

  Hold(bob_, tree, StoreRead::kAnyone);
  WhilePumping([&] { got = Client(alice_).Get(tree.id(), sink, false, now_); });
  ASSERT_TRUE(got) << got.error().message;
  EXPECT_TRUE(got->complete());
  EXPECT_EQ(sink.bytes, bytes);

  // Withheld: refused, even with its bytes gone.
  ASSERT_TRUE(db_->Withhold(tree.id()));
  WhilePumping([&] { got = Client(alice_).Get(tree.id(), sink, true, now_); });
  ASSERT_TRUE(got);
  EXPECT_EQ(got->outcome.code, StoreCode::kBlobWithheld);
  EXPECT_TRUE(db_->Release(alice_.id, tree.id()));
  EXPECT_TRUE(db_->Release(bob_.id, tree.id()));
  ASSERT_TRUE(db_->TakeUnheld());
  WhilePumping([&] { got = Client(alice_).Get(tree.id(), sink, true, now_); });
  ASSERT_TRUE(got);
  EXPECT_EQ(got->outcome.code, StoreCode::kBlobWithheld);
}

TEST_F(StoreEndpointTest, AGetAsksAnyChunkAndPastTheEndIsRefusedAlone) {
  const auto bytes = BlobBytes(kMiB + 10);
  const BlobTree tree = TreeOf(bytes);
  Hold(alice_, tree);
  MemorySource source(bytes);
  Roe<StorePutResult> put = Error("not run");
  WhilePumping([&] { put = Client(alice_).Put(tree, source, now_); });
  ASSERT_TRUE(put && put->complete);

  WhilePumping([&] {
    HarnessChannel channel(*h_->runtime_a);
    ASSERT_TRUE(channel.Open(port_a_, "relay")) << channel.Why();
    ASSERT_TRUE(channel.Send(Json(Open("get", &alice_, tree.id()))));
    auto opened = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(opened);
    EXPECT_EQ(opened->body.getNonNegInt("byte_length"), std::optional<uint64_t>(bytes.size()));
    EXPECT_EQ(opened->body.getNonNegInt("chunk_count"), std::optional<uint64_t>(2));

    ASSERT_TRUE(channel.Send(Json(StoreChunkAsk(2))));
    auto refused = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(refused);
    EXPECT_EQ(refused->code, "bad_chunk");
    EXPECT_EQ(refused->body.getNonNegInt("chunk"), std::optional<uint64_t>(2));

    ASSERT_TRUE(channel.Send(Json(StoreChunkAsk(1)))); // the channel stayed open
    auto head = AnswerOf(channel.Receive(std::chrono::seconds{8}));
    ASSERT_TRUE(head);
    ASSERT_EQ(head->status, 200);
    std::vector<std::string> proof;
    for (const Value& hash : head->body.getArray("proof")->elements) {
      proof.push_back(std::get<std::string>(hash));
    }
    auto chunk = channel.Receive(std::chrono::seconds{8});
    ASSERT_TRUE(chunk);
    const auto path = ReadBlobProof(proof);
    ASSERT_TRUE(path);
    EXPECT_EQ(CheckBlobChunk(tree.id(), bytes.size(), 1, *chunk, *path), BlobChunkCheck::kOk);
  });
}

TEST_F(StoreEndpointTest, PastTheReadAllowanceAGetIsRefusedWithWhenToTryAgain) {
  store::StoreLimits limits;
  limits.read_bytes_per_day = kMiB + 1;
  Open(limits);
  Serve();
  const auto bytes = BlobBytes(2 * kMiB);
  const BlobTree tree = TreeOf(bytes);
  Hold(alice_, tree);
  MemorySource source(bytes);
  Roe<StorePutResult> put = Error("not run");
  WhilePumping([&] { put = Client(alice_).Put(tree, source, now_); });
  ASSERT_TRUE(put && put->complete);

  MemorySink sink;
  Roe<StoreGetResult> got = Error("not run");
  WhilePumping([&] { got = Client(alice_).Get(tree.id(), sink, true, now_); });
  ASSERT_TRUE(got) << got.error().message;
  EXPECT_EQ(got->outcome.code, StoreCode::kReadLimit);
  EXPECT_EQ(got->outcome.retry_at, store::StoreNextDayStart(now_));
}

// STORE.md § Timeouts: a channel that waits 8 s for the next message is closed.
TEST_F(StoreEndpointTest, AQuietChannelIsClosed) {
  HarnessChannel channel(*h_->runtime_a);
  std::atomic<bool> opened{false};
  WhilePumping([&] { opened = channel.Open(port_a_, "relay"); });
  ASSERT_TRUE(opened);
  ASSERT_TRUE(channel.Send(Json(Open("get", &alice_, TreeOf(BlobBytes(10)).id()))));
  h_->PumpUntil([&] { return channel.Closed(); }, 2000);
  EXPECT_TRUE(channel.Closed()) << "refused blob_not_found, which ends the transfer";

  HarnessChannel quiet(*h_->runtime_a);
  opened = false;
  WhilePumping([&] { opened = quiet.Open(port_a_, "relay"); });
  ASSERT_TRUE(opened);
  h_->PumpUntil([&] { return endpoint_->Transfers() > 0; }, 200);
  h_->PumpUntil([&] { return quiet.Closed(); }, 12000);
  EXPECT_TRUE(quiet.Closed());
  EXPECT_EQ(endpoint_->Transfers(), 0u);
}

} // namespace
