#pragma once

#include "app/StatusHttpProtocol.h"
#include "common/Error.h"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * Small HTTP/1.1 admin server for pp-node ops (/healthz, /status, /metrics, POST /control/state), on pp-cpp-core's
 * pp::http. Not peer-facing — default bind is loopback; set STATUS_ADDR / --status-addr to expose.
 *
 * What a client can hold: each request must arrive within 5 s of its first byte (408 past it), take at most 16 KiB
 * (431 for headers over it, 413 for a body), and every connection closes after one answer. Four workers answer;
 * a connection while all four are busy is closed at once. Requests are answered one at a time
 * (StatusHttpProtocol's handler, the snapshot and the actions never run concurrently).
 */
class StatusHttpServer {
public:
  using SnapshotFn = std::function<StatusHttpSnapshot()>;
  /**
   * Asked first, for every request (before the token): an answer, or nullopt to leave it to the status routes. The
   * home page's (NodeHomePage), which checks its own clients.
   */
  using PageFn = std::function<std::optional<StatusHttpResponse>(const StatusHttpRequest&)>;

  StatusHttpServer();
  ~StatusHttpServer();

  StatusHttpServer(const StatusHttpServer&) = delete;
  StatusHttpServer& operator=(const StatusHttpServer&) = delete;

  /**
   * Binds `bind` (a numeric host; port 0: any free port, see BoundEndpoint) and serves on a background thread.
   * An error (a bad host, a port in use) is returned here, with nothing left running.
   */
  Roe<void> Start(const StatusHttpBind& bind, StatusHttpAuthConfig auth, SnapshotFn snapshot,
                  StatusHttpActions actions = {}, PageFn page = {});

  /** Stops listening and waits for the requests in flight: no handler runs after it returns. */
  void Stop();

  bool IsRunning() const { return running_.load(); }
  /** `host:port` as bound (the port the OS chose for 0); empty when not started. */
  std::string BoundEndpoint() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  std::thread thread_;
  std::atomic<bool> running_{false};
};

} // namespace pp::node
