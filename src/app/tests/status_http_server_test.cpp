#include "app/StatusHttpServer.h"
#include "core/sockets/TcpSockets.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pp::core {}
namespace pp::crypto {}
namespace core = ::pp::core;
namespace crypto = ::pp::crypto;
using namespace ::pp::core;

namespace pp::node {
using namespace ::pp::core;
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;
using std::chrono::seconds;

/** Polls `done` every 10 ms until it holds or `within` passes; whether it held. */
template <typename Done>
bool Eventually(Done done, milliseconds within) {
  const auto until = Clock::now() + within;
  while (!done()) {
    if (Clock::now() >= until) {
      return false;
    }
    std::this_thread::sleep_for(milliseconds(10));
  }
  return true;
}

/** What a connection read until the server closed it (or `within` passed: then `closed` is false). */
struct Read {
  std::string text;
  bool closed = false;
};

/** Reads until the server's end or a reset, sending `drip` (if any) every 100 ms meanwhile. */
Read ReadToClose(const sockets::OwnedSocket& socket, milliseconds within, const std::string& drip = {}) {
  sockets::SetNonBlocking(socket.Get(), true);
  Read read;
  const auto until = Clock::now() + within;
  auto next_drip = Clock::now() + milliseconds(100);
  while (Clock::now() < until) {
    char buffer[4096];
    const long n = sockets::Recv(socket.Get(), buffer, sizeof(buffer));
    if (n > 0) {
      read.text.append(buffer, static_cast<size_t>(n));
      continue;
    }
    if (n == 0 || !sockets::WouldBlock()) {
      read.closed = true; // its end, or a reset
      return read;
    }
    if (!drip.empty() && Clock::now() >= next_drip) {
      sockets::Send(socket.Get(), drip.data(), drip.size());
      next_drip += milliseconds(100);
    }
    std::this_thread::sleep_for(milliseconds(5));
  }
  return read;
}

class StatusHttpServerTest : public ::testing::Test {
protected:
  void Start(StatusHttpAuthConfig auth = {}, StatusHttpServer::SnapshotFn snapshot = {},
             StatusHttpActions actions = {}) {
    if (!snapshot) {
      snapshot = []() { return StatusHttpSnapshot{}; };
    }
    StatusHttpBind bind;
    bind.host = "127.0.0.1";
    bind.port = 0;
    auto started = server_.Start(bind, std::move(auth), std::move(snapshot), std::move(actions));
    ASSERT_TRUE(static_cast<bool>(started)) << started.error().message;
    const std::string bound = server_.BoundEndpoint();
    ASSERT_EQ(bound.rfind("127.0.0.1:", 0), 0u) << bound;
    port_ = static_cast<uint16_t>(std::stoi(bound.substr(bound.rfind(':') + 1)));
    ASSERT_NE(port_, 0);
    // The server's workers are up once one answers (until then a connection could find them all "busy").
    // (Any answer: a server with a token answers 401.)
    ASSERT_TRUE(Eventually(
        [this] { return Ask("GET /healthz HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").rfind("HTTP/1.1 ", 0) == 0; },
        seconds(5)));
  }
  void TearDown() override { server_.Stop(); }

  sockets::OwnedSocket Connect() {
    auto socket = sockets::ConnectLoopback(port_);
    EXPECT_TRUE(static_cast<bool>(socket)) << (socket ? "" : socket.error().message);
    return sockets::OwnedSocket(socket ? *socket : sockets::kInvalid);
  }

  /** Sends `request` on a new connection and returns everything the server sent before closing it. */
  std::string Ask(const std::string& request) {
    auto socket = sockets::ConnectLoopback(port_);
    if (!socket) {
      return {};
    }
    sockets::OwnedSocket client(*socket);
    if (!sockets::SendAll(client.Get(), request)) {
      return {};
    }
    return ReadToClose(client, seconds(5)).text;
  }

  StatusHttpServer server_;
  uint16_t port_ = 0;
};

std::string BodyOf(const std::string& response) {
  const size_t at = response.find("\r\n\r\n");
  return at == std::string::npos ? std::string() : response.substr(at + 4);
}

// A connection that sends no request is closed after the wait, not held forever.
TEST_F(StatusHttpServerTest, AConnectionThatSendsNothingIsClosedAfterTheDeadline) {
  Start();
  auto idle = Connect();
  EXPECT_FALSE(ReadToClose(idle, milliseconds(1000)).closed) << "not before the deadline";
  EXPECT_TRUE(ReadToClose(idle, seconds(6)).closed);
}

// A request that never completes (a header line every 100 ms) is answered 408 at the deadline, 5 s after its first
// byte, and closed: a slow client holds a worker only that long.
TEST_F(StatusHttpServerTest, ADrippingRequestIsAnswered408AtTheDeadline) {
  Start();
  auto client = Connect();
  const auto start = Clock::now();
  ASSERT_TRUE(sockets::SendAll(client.Get(), "GET /status HTTP/1.1\r\nHost: 127.0.0.1\r\n"));
  const Read read = ReadToClose(client, seconds(10), "X-Slow: 1\r\n");
  const auto elapsed = Clock::now() - start;
  EXPECT_TRUE(read.closed);
  EXPECT_EQ(read.text.rfind("HTTP/1.1 408", 0), 0u) << read.text;
  EXPECT_GE(elapsed, milliseconds(4500)) << "not before the deadline";
  EXPECT_LT(elapsed, milliseconds(7500)) << "and soon after it";
}

// A request over 16 KiB is refused, the connection closed: headers over it with 431, a body with 413. A control body
// over 1 KiB is refused too.
TEST_F(StatusHttpServerTest, ARequestOverItsSizeIsRefused) {
  Start();
  std::string headers = "GET /status HTTP/1.1\r\nHost: 127.0.0.1\r\n";
  for (int i = 0; headers.size() < 17 * 1024; ++i) {
    headers += "X-Pad-" + std::to_string(i) + ": " + std::string(1000, 'p') + "\r\n"; // each line within its own limit
  }
  headers += "\r\n";
  const std::string too_many_headers = Ask(headers);
  EXPECT_EQ(too_many_headers.rfind("HTTP/1.1 431", 0), 0u) << too_many_headers.substr(0, 80);

  const std::string too_big_body =
      Ask("POST /control/state HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
          "Content-Length: 20000\r\n\r\n");
  EXPECT_EQ(too_big_body.rfind("HTTP/1.1 413", 0), 0u) << too_big_body;

  const std::string big_control_body =
      Ask("POST /control/state HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\n"
          "Content-Length: 2000\r\n\r\n" +
          std::string(2000, ' '));
  EXPECT_EQ(big_control_body.rfind("HTTP/1.1 413", 0), 0u) << big_control_body;

  const std::string ok = Ask("GET /healthz HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
  EXPECT_EQ(ok.rfind("HTTP/1.1 200", 0), 0u) << "a request within the limits is answered";
}

// Four workers answer. While four connections hold them, a fifth is closed at once, unanswered; once they go, the
// server answers again.
TEST_F(StatusHttpServerTest, AConnectionWhileEveryWorkerIsBusyIsClosedAtOnce) {
  Start();
  std::vector<sockets::OwnedSocket> held;
  for (int i = 0; i < 4; ++i) {
    held.push_back(Connect());
  }
  auto fifth = Connect();
  ASSERT_TRUE(sockets::SendAll(fifth.Get(), "GET /healthz HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"));
  const Read refused = ReadToClose(fifth, milliseconds(1000));
  EXPECT_TRUE(refused.closed);
  EXPECT_EQ(refused.text, "") << "no answer";

  held.clear();
  EXPECT_TRUE(Eventually(
      [this] { return Ask("GET /healthz HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").rfind("HTTP/1.1 200", 0) == 0; },
      seconds(5)));
}

// The answer is written in full and the connection closed, the body after the head.
TEST_F(StatusHttpServerTest, AnAnswerIsWrittenWholeThenTheConnectionCloses) {
  Start();
  const std::string response = Ask("GET /status HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n");
  EXPECT_EQ(response.rfind("HTTP/1.1 200", 0), 0u) << response;
  EXPECT_NE(response.find("Connection: close\r\n"), std::string::npos) << response;
  EXPECT_NE(response.find("Cache-Control: no-store\r\n"), std::string::npos) << response;
  EXPECT_EQ(BodyOf(response).substr(0, 1), "{");
}

// What the handler reads arrives whole: the token, the path and its query, the body, the Host and Origin headers.
TEST_F(StatusHttpServerTest, TheRequestReachesTheHandlerWhole) {
  StatusHttpAuthConfig auth;
  auth.bearer_token = "tok";
  std::mutex seen; // the handler runs on the server's worker
  std::vector<std::string> states;
  std::vector<std::string> finds;
  const auto copy = [&seen](const std::vector<std::string>& of) {
    std::lock_guard<std::mutex> lock(seen);
    return of;
  };
  StatusHttpActions actions;
  actions.set_state = [&seen, &states](const std::string& state) {
    std::lock_guard<std::mutex> lock(seen);
    states.push_back(state);
    return true;
  };
  actions.dht_find = [&seen, &finds](const std::string& peer_id) {
    std::lock_guard<std::mutex> lock(seen);
    finds.push_back(peer_id);
    return true;
  };
  Start(auth, {}, actions);

  EXPECT_EQ(Ask("GET /status HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").rfind("HTTP/1.1 401", 0), 0u) << "no token";
  EXPECT_EQ(Ask("GET /nope HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n").rfind("HTTP/1.1 401", 0), 0u) << "token first";
  EXPECT_EQ(
      Ask("GET /status HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer tok\r\n\r\n").rfind("HTTP/1.1 200", 0), 0u);
  EXPECT_EQ(Ask("PUT /status HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer tok\r\nContent-Length: 0\r\n\r\n")
                .rfind("HTTP/1.1 405", 0),
            0u);

  const std::string body = R"({"state":"draining"})";
  const std::string post =
      "POST /control/state HTTP/1.1\r\nHost: 127.0.0.1:18518\r\nAuthorization: Bearer tok\r\n"
      "Content-Type: application/json\r\nContent-Length: " +
      std::to_string(body.size()) + "\r\n";
  EXPECT_EQ(Ask(post + "Origin: http://example.com\r\n\r\n" + body).rfind("HTTP/1.1 403", 0), 0u) << "a browser's";
  EXPECT_TRUE(copy(states).empty());
  const std::string applied = Ask(post + "\r\n" + body);
  EXPECT_EQ(applied.rfind("HTTP/1.1 200", 0), 0u) << applied;
  const auto applied_states = copy(states);
  ASSERT_EQ(applied_states.size(), 1u);
  EXPECT_EQ(applied_states.front(), "draining");

  const std::string found =
      Ask("GET /dht/find?peer_id=QmTWkSQAcGsETogTFKrPJ3GzdHG3vP9UwXVyp2HeK9YBvP HTTP/1.1\r\n"
          "Host: 127.0.0.1\r\nAuthorization: Bearer tok\r\n\r\n");
  EXPECT_EQ(found.rfind("HTTP/1.1 202", 0), 0u) << found;
  const auto asked = copy(finds);
  ASSERT_EQ(asked.size(), 1u);
  EXPECT_EQ(asked.front(), "QmTWkSQAcGsETogTFKrPJ3GzdHG3vP9UwXVyp2HeK9YBvP");
}

// Stop with a request in flight: the listener closes at once, Stop waits for the handler, and the client still gets
// its answer. No handler runs after Stop returns.
TEST_F(StatusHttpServerTest, StopWaitsForTheRequestInFlight) {
  std::mutex mutex;
  std::condition_variable changed;
  bool block = false;
  bool entered = false;
  bool released = false;
  std::atomic<int> answered{0};
  Start({}, [&]() {
    std::unique_lock<std::mutex> lock(mutex);
    if (block) {
      entered = true;
      changed.notify_all();
      changed.wait(lock, [&] { return released; });
    }
    ++answered;
    return StatusHttpSnapshot{};
  });
  const int before = answered.load(); // Start's own readiness probe
  {
    std::lock_guard<std::mutex> lock(mutex);
    block = true;
  }

  auto client = Connect();
  ASSERT_TRUE(sockets::SendAll(client.Get(), "GET /status HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"));
  {
    std::unique_lock<std::mutex> lock(mutex);
    ASSERT_TRUE(changed.wait_for(lock, seconds(5), [&] { return entered; })) << "the handler runs";
  }

  std::atomic<bool> stopped{false};
  int answered_when_stopped = -1;
  std::thread stopper([&] {
    server_.Stop();
    answered_when_stopped = answered.load();
    stopped.store(true);
  });
  // Stop has begun: the listener is closed, so a new connection is refused.
  EXPECT_TRUE(Eventually([this] { return !sockets::ConnectLoopback(port_); }, seconds(5)));
  EXPECT_FALSE(stopped.load()) << "Stop waits for the handler";

  {
    std::lock_guard<std::mutex> lock(mutex);
    released = true;
  }
  changed.notify_all();
  stopper.join();
  EXPECT_EQ(answered_when_stopped, before + 1) << "the request in flight was answered before Stop returned";
  const Read read = ReadToClose(client, seconds(5));
  EXPECT_EQ(read.text.rfind("HTTP/1.1 200", 0), 0u) << read.text;
  EXPECT_FALSE(server_.IsRunning());
  EXPECT_EQ(server_.BoundEndpoint(), "");
}

TEST(StatusHttpServerBindTest, ANonNumericHostIsRefused) {
  StatusHttpServer server;
  StatusHttpBind bind;
  bind.host = "localhost";
  bind.port = 0;
  auto started = server.Start(bind, StatusHttpAuthConfig{}, []() { return StatusHttpSnapshot{}; });
  ASSERT_FALSE(static_cast<bool>(started));
  EXPECT_EQ(started.error().message, "invalid status HTTP bind host: localhost");
  EXPECT_FALSE(server.IsRunning());
}

// A port in use is Start's error, with nothing left running.
TEST(StatusHttpServerBindTest, APortInUseIsStartsError) {
  StatusHttpServer first;
  StatusHttpBind bind;
  bind.host = "127.0.0.1";
  bind.port = 0;
  ASSERT_TRUE(static_cast<bool>(first.Start(bind, StatusHttpAuthConfig{}, []() { return StatusHttpSnapshot{}; })));
  const std::string bound = first.BoundEndpoint();
  bind.port = static_cast<uint16_t>(std::stoi(bound.substr(bound.rfind(':') + 1)));

  StatusHttpServer second;
  auto started = second.Start(bind, StatusHttpAuthConfig{}, []() { return StatusHttpSnapshot{}; });
  ASSERT_FALSE(static_cast<bool>(started));
  EXPECT_NE(started.error().message.find("cannot listen on " + bound), std::string::npos) << started.error().message;
  EXPECT_FALSE(second.IsRunning());
  EXPECT_TRUE(first.IsRunning());
}

} // namespace
} // namespace pp::node
