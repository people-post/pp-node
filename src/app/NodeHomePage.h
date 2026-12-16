#pragma once

#include "app/NodeKeptPin.h"
#include "app/StatusHttpProtocol.h"

#include "core/base/Secret.h"

#include "common/Error.h"

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * The home page (projects/home-node HN003, HN004; DESIGN § 4): `/` and `/setup` on the status server, for a node set up
 * from a browser on the home network.
 *
 * **First-run mode.** With no PIN from `--pin`, PP_PIN or the kept file, the start waits in AskPin while the page asks
 * for one. A new node (no vault yet) asks twice, at least six digits, and creates its vault with it; a node whose kept
 * PIN was lost (its data restored without it) asks once and opens its vault with it. Either way the PIN is kept
 * (NodeKeptPin.h) and the start goes on in the same process. Then the page says the node runs, and where its PIN is
 * kept and what that protects (HN004's detail).
 *
 * **Who gets an answer.** Only clients on private addresses (loopback, RFC 1918, link-local, IPv6 unique-local), and
 * only for a Host that names a home host (an address, a one-label name, `.local`, `.lan`, `.home.arpa`), so a site the
 * browser visits cannot rebind its own name to the node. A form post must carry the page's token, and come from the
 * page's own origin when the browser says one. Wrong PINs: five a minute, then 429.
 */
class NodeHomePage {
public:
  using Clock = std::function<std::chrono::steady_clock::time_point()>;
  /** Tries a posted PIN: keeps it and opens the vault with it, or says why not. */
  using TryPinFn = std::function<Roe<void>(const SecretText& pin)>;

  static constexpr size_t kMinPinDigits = 6;
  static constexpr size_t kMaxPinDigits = 64;
  static constexpr size_t kTriesPerMinute = 5;

  /** `token`: the form's token (a fresh random one when empty); `clock`: steady_clock when unset. */
  explicit NodeHomePage(std::string token = {}, Clock clock = {});

  /** For the status server (StatusHttpServer::PageFn): an answer for `/` and `/setup`, nullopt for any other path. */
  std::optional<StatusHttpResponse> Handle(const StatusHttpRequest& request);

  /**
   * Shows the PIN form and waits until a posted PIN passes `try_pin` (returned), or `stopped` says to give up (an
   * error). `new_pin`: no vault yet, so the PIN is asked twice. `try_pin` runs on the server's thread while this waits.
   */
  Roe<SecretText> AskPin(bool new_pin, KeptPinPlace place, TryPinFn try_pin, const std::function<bool()>& stopped);

  /** The node runs: the page says so, with its PeerId and where its PIN is (`place.path` empty: given, not kept). */
  void SetRunning(std::string peer_id, KeptPinPlace place);

  const std::string& Token() const { return token_; }

  /** Loopback, RFC 1918, link-local or IPv6 unique-local (an IPv4-mapped IPv6 address as its IPv4 one). */
  static bool IsPrivateClient(std::string_view address);
  /** A Host header (port allowed) naming a home host: an IP address, a one-label name, `.local`, `.lan`, `.home.arpa`. */
  static bool IsHomeHost(std::string_view host);

private:
  enum class State { kStarting, kAskNewPin, kAskKnownPin, kRunning };

  StatusHttpResponse PinForm(int status, const std::string& error) const;
  StatusHttpResponse Post(const StatusHttpRequest& request);
  bool TooManyTries();

  std::string token_;
  Clock clock_;
  std::mutex mutex_;
  std::condition_variable changed_;
  State state_ = State::kStarting;
  KeptPinPlace place_;
  std::string peer_id_;
  TryPinFn try_pin_;
  std::optional<SecretText> accepted_;
  std::deque<std::chrono::steady_clock::time_point> wrong_tries_;
};

} // namespace pp::node
