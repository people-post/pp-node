#pragma once

#include "node/relay/RelayCalls.h"

#include "core/net/RelayLink.h"
#include "core/net/certificate/RelayCertificate.h"
#include "core/crypto/MlDsa.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/** How long a claim secret lives once made (CLAIM.md § The secret). */
inline constexpr int64_t kClaimSecretLifeMs = 30 * 60 * 1000;
/** `claim_request` and `claim` calls a minute; past it, `busy` (CLAIM.md § The secret: a node may cap them). */
inline constexpr size_t kClaimCallsPerMinute = 30;

/**
 * A node's claim (pp-specs contracts/relay/CLAIM.md) while its relay has no certificate: the one-time secret (memory
 * only, 30 minutes, once, until the node stops), and the certificate a claim installed. The claim calls, the relay's
 * `relay_identity` and the home page share it; every member is read and written under its lock.
 */
class RelayClaim {
public:
  using Clock = std::function<int64_t()>;

  /** `clock`: Unix ms (the system clock when unset). */
  explicit RelayClaim(Clock clock = {});

  /** The live secret, made when none is live (none yet, spent, or past its 30 minutes); empty once claimed. */
  std::string Secret();
  /** When the live secret ends (Unix ms); 0 when there is none. */
  int64_t SecretEnds() const;
  /** `secret` is the live one (compared in constant time). A wrong one changes nothing. */
  bool SecretMatches(const std::string& secret) const;

  /** One more claim call, within kClaimCallsPerMinute (false: answer `busy`). */
  bool AllowCall();

  bool Claimed() const;
  /** The certificate a claim installed; null before one took. */
  std::shared_ptr<const core::RelayCertificate> Certificate() const;
  /** The claim took: the secret is spent and `certificate` kept. */
  void Took(std::shared_ptr<const core::RelayCertificate> certificate);
  /** True once after a claim took: the node then restarts its services to serve as the claimed relay. */
  bool TakeClaimed();

private:
  int64_t Now() const;

  Clock clock_;
  mutable std::mutex mu_;
  std::string secret_;
  int64_t secret_ends_ = 0;
  std::deque<int64_t> calls_;
  std::shared_ptr<const core::RelayCertificate> certificate_;
  bool claimed_ = false;
  bool taken_ = false;
};

/** What the claim calls need of the node. */
struct RelayClaimContext {
  /** The relay role's folder: its signing key, and where the certificate is installed. */
  std::string work_dir;
  /** The node's PeerId: the audience of `claim`, and what the certificate must certify. */
  std::string peer_id;
  /** The node's typed transport key (the request card's). */
  core::ByteVector transport_typed;
  /** The addresses the link names (ClaimLinkAddresses). */
  std::function<std::vector<std::string>()> addrs;
  /** The relays holding the node's reservations, best first (MeshHost::AdvertisedRelays): the link names them. */
  std::function<std::vector<std::string>()> relays;
  /** Unix ms; the system clock when unset. */
  std::function<int64_t()> clock;
};

/**
 * The claim code's addresses: the code is read on the node's home network, so its private IPv4 listen addresses come
 * first (a home without IPv6 has only those), then the advertised (verified) ones, then `hints` (a router mapping
 * nobody verified yet, projects/home-node DESIGN § 8: one to try among others, never advertised), then the rest it
 * listens on. Each once, in that order; RelayDialHints keeps the first few.
 */
std::vector<std::string> ClaimCodeAddresses(const std::vector<std::string>& listen,
                                            const std::vector<std::string>& advertised,
                                            const std::vector<std::string>& hints = {});
/**
 * The link's addresses, answered to the claim: it is kept and shared, so the advertised (verified) ones come first,
 * then `hints` (as above), then the private IPv4 listen ones (the app on the home network).
 */
std::vector<std::string> ClaimLinkAddresses(const std::vector<std::string>& listen,
                                            const std::vector<std::string>& advertised,
                                            const std::vector<std::string>& hints = {});

/**
 * Adds `claim_request` and `claim` (CLAIM.md § The calls) to `calls`, answered while `claim` has not taken. Once it
 * took, until the node restarts as the claimed relay, the router's other calls are refused `busy` with `retry_after_s`
 * (relay_identity still answers, with the new certificate).
 */
void AddClaimCalls(RelayCallRouter& calls, std::shared_ptr<RelayClaim> claim, RelayClaimContext context);

/**
 * The claim code (CLAIM.md § The claim code) for `peer_id` at `addrs` and through `relays` (the relays holding its
 * reservations, best first), with `claim`'s live secret; none once claimed.
 */
std::optional<std::string> RelayClaimCode(RelayClaim& claim, const std::string& peer_id,
                                          const std::vector<std::string>& addrs,
                                          const std::vector<std::string>& relays = {},
                                          core::RelayLinkForm form = core::RelayLinkForm::kText);

} // namespace pp::node::relay
