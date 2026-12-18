#pragma once

#include "app/NodeKeptPin.h"
#include "app/NodeOwnerStatus.h"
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
#include <vector>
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

  /**
   * `token`: the form's token (a fresh random one when empty); `clock`: steady_clock when unset. `private_only`: every
   * route of the status server answers private clients only (a home node's status port without a token).
   */
  explicit NodeHomePage(std::string token = {}, Clock clock = {}, bool private_only = false);

  /**
   * For the status server (StatusHttpServer::PageFn): an answer for `/` and `/setup`, nullopt for any other path (a
   * refusal instead, for a client that is not private, when `private_only`).
   */
  std::optional<StatusHttpResponse> Handle(const StatusHttpRequest& request);

  /**
   * Shows the PIN form and waits until a posted PIN passes `try_pin` (returned), or `stopped` says to give up (an
   * error). `new_pin`: no vault yet, so the PIN is asked twice. `try_pin` runs on the server's thread while this waits.
   */
  Roe<SecretText> AskPin(bool new_pin, KeptPinPlace place, TryPinFn try_pin, const std::function<bool()>& stopped);

  /** The mesh's reachability, as its status JSON words it. */
  struct Reach {
    /** "reachable" or another status word; empty: not known yet. */
    std::string status;
    /** Why not reached directly (`no_router_protocol`, `double_nat`, …); empty: none given. */
    std::string reason;
    /** The verdict's path: `direct`, `mapped`, `relayed`, `unreachable`; empty or `unknown`: not known yet. */
    std::string path;
  };

  /**
   * The node runs: the page says so, with its PeerId, where its PIN is (`place.path` empty: given, not kept) and its
   * reach (`reach`).
   */
  void SetRunning(std::string peer_id, KeptPinPlace place, std::function<Reach()> reach = {});

  /**
   * The node seems to be in a container on a bridge network (BridgeSuspected): while it is not reachable for a reason a
   * bridge gives (no router answered a mapping, an unverified forward, or no reason given) the page says to give it the
   * host's network, above its reach; and clients from the container ranges are refused, since a
   * bridge's proxy makes every client look private.
   */
  void SetBridgeSuspected(bool suspected);

  using TextFn = std::function<std::optional<std::string>()>;
  /** A claim code in its two forms (pp-specs contracts/relay/CLAIM.md § The claim code), with the same secret. */
  struct ClaimCodes {
    /** The text form: every address and relay, to copy. */
    std::string text;
    /** The QR form: fewer addresses and relays, within the QR's size; drawn as a QR. Empty: none drawn. */
    std::string qr;
  };
  using ClaimFn = std::function<std::optional<ClaimCodes>()>;
  /**
   * The claim (HN005; CLAIM.md), shown while the node runs: `code`, the claim code while it can be claimed (its secret
   * made or renewed as it is asked); `owner`, the owning account once claimed, shown by the start and end of its id,
   * with no secret.
   */
  void SetClaim(ClaimFn code, TextFn owner);

  using OwnerStatusFn = std::function<std::vector<OwnerStatusLine>()>;
  /**
   * The owner's status (HN006), shown while the node runs: whether it is up (first), and in use and paid (after its
   * reach). Read as the page is asked for; nothing in it is a secret.
   */
  void SetOwnerStatus(OwnerStatusFn lines);

  /** `text` as a QR code (low error correction, a 4-module border), an inline SVG; empty when it doesn't fit one. */
  static std::string QrSvg(const std::string& text);

  /** `account:` and the start and end of the id, as the app shows an account to compare (`account:abcdef…uvwxyz`). */
  static std::string ShortAccount(const std::string& account_id);

  const std::string& Token() const { return token_; }

  /** Loopback, RFC 1918, link-local or IPv6 unique-local (an IPv4-mapped IPv6 address as its IPv4 one). */
  static bool IsPrivateClient(std::string_view address);
  /** A Host header (port allowed) naming a home host: an IP address, a one-label name, `.local`, `.lan`, `.home.arpa`. */
  static bool IsHomeHost(std::string_view host);
  /** In a default container network: Docker's 172.17–172.31, Podman's 10.88/16, slirp4netns' 10.0.2/24 (IPv4). */
  static bool IsContainerDefaultAddress(std::string_view address);
  /**
   * A heuristic, not proof: in a container (`in_container`: /.dockerenv or /run/.containerenv), with every address of
   * its own (IPv4, not loopback) in a default container network. Host networking shows the home's addresses instead.
   */
  static bool BridgeSuspected(bool in_container, const std::vector<std::string>& own_addresses);
  /** This host's IPv4 addresses, loopback left out. */
  static std::vector<std::string> OwnIpv4Addresses();
  /** /.dockerenv or /run/.containerenv. */
  static bool InContainer();

private:
  enum class State { kStarting, kAskNewPin, kAskKnownPin, kRunning };

  StatusHttpResponse PinForm(int status, const std::string& error) const;
  StatusHttpResponse Post(const StatusHttpRequest& request);
  bool TooManyTries();

  std::string token_;
  Clock clock_;
  bool private_only_ = false;
  bool bridge_suspected_ = false;
  std::function<Reach()> reach_;
  ClaimFn claim_code_;
  TextFn owner_;
  OwnerStatusFn owner_status_;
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
