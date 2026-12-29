#pragma once

#include "node/relay/RelayCalls.h"
#include "node/relay/Periodic.h"
#include "node/relay/RelayEndpoint.h"
#include "node/relay/PaymentWatcher.h"
#include "node/relay/RelayOffers.h"
#include "node/relay/RelayPayments.h"
#include "node/relay/RelayRegistrations.h"
#include "node/relay/RelaySettings.h"
#include "node/relay/RelayStanding.h"
#include "core/net/RelayLink.h"
#include "core/net/RelayOwner.h"
#include "core/net/certificate/RelayCertificate.h"
#include "mesh/host/MeshHost.h"
#include "common/Error.h"
#include "common/metrics/MetricsRegistry.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

/**
 * The relay capability (projects/node-services SV007; node-relay NR001). A node service's code is in its own
 * namespace, <service>: the symbol check that keeps a build's services out of the other build is made from the
 * service's name (apps/node/CMakeLists.txt), so moving a service between pp-node and pp-node-plus renames nothing here.
 */
namespace pp::node::relay {
using namespace ::pp::core;

class RelayClaim;

/** `owner-members`' page size (pp-specs contracts/relay/OWNER_STATUS.md): core's. */
inline constexpr size_t kOwnerMembersPage = core::kRelayOwnerMembersPageMax;

/**
 * `owner-members`' answer (OWNER_STATUS.md § `owner-members`), checked at `now_ms`: the registrations held whose end has
 * not passed, in account order after `body`'s `after`, at most kOwnerMembersPage with `next_after` when more follow;
 * each with its standing, and with `payment` (pay-quote's status) when `payments` is given (a relay that takes
 * payment) and the row is not the owner's.
 */
RelayAnswer OwnerMembersAnswer(const RelayRegistrations& registrations, const RelayPayments* payments, int64_t now_ms,
                               const Object& body);

/**
 * The relay role: with it on, this pp-node-plus is a relay, a serving endpoint of its owner that accounts register
 * with (pp-specs contracts/relay § Names). It serves the relay protocol over Amp (`/pp/rpc/relay/1.0.0`) and proves
 * who it is with its certificate (`relay_identity`), and admits accounts: its owner (the certificate's `owner`) and
 * whoever the owner invites (RelayRegistrations; NR008). The services it serves (the mailbox, …) are capabilities of
 * their own that add their calls while it starts.
 *
 * Lifecycle, once the mesh is up: Start (prepares, adds the role's own calls), each service's Start (adds its calls to
 * Calls()), Serve (serves the endpoint on Amp's port on the mesh's node and advertises the protocol). Stop, after the
 * services, before MeshHost::Stop: the port holds the node's runtime.
 */
class RelayService {
public:
  struct Options {
    /**
     * The role's own directory: `<profile dir>/relay` (its registrations, its certificate and signing key as `pp-node
     * operator` puts them there).
     */
    std::string work_dir;
    RelaySettings settings;
    /** Epoch milliseconds, for reading the certificate; empty: the system clock. */
    std::function<int64_t()> clock;
    /**
     * The node's typed transport key (its identity's ML-DSA key): with it, a relay with no certificate can be claimed
     * (pp-specs contracts/relay/CLAIM.md: `claim_request`, `claim`; ClaimCode). Empty: it can't.
     */
    core::ByteVector transport_typed;
    /**
     * The ledger networks this node can read for payment (its network cards' and settings' ids, RP003): a priced offer
     * on another is refused. Empty: none, so the relay takes free offers only.
     */
    std::function<std::vector<std::string>()> payment_networks;
    /** The ledger of a payment network, for the watcher and quotes (RP003); empty: none, so no quote is made. */
    PaymentWatcher::Resolve payment_ledger;
  };

  RelayService() = default;
  ~RelayService(); // Stop
  RelayService(const RelayService&) = delete;
  RelayService& operator=(const RelayService&) = delete;

  /**
   * Prepares the role on `mesh`'s runtime when its settings enable it (else does nothing): reads its certificate when
   * one is set (LoadRelayCertificate: a wrong one fails the start), adds `relay_identity`. Not serving yet.
   */
  Roe<void> Start(mesh::MeshHost& mesh, Options options);
  /** The calls this relay will serve: each service adds its own between Start and Serve. */
  RelayCallRouter& Calls() { return calls_; }
  /**
   * Adds `op`, a call only the owner makes (pp-specs OWNER_STATUS.md): `owner_only` for any other caller, else the
   * signed call checked (RelayRegistrations::CheckOwnerCall) and `answer` given its body. Between Start and Serve.
   */
  void AddOwnerCall(std::string op, std::function<RelayAnswer(const Object& body)> answer);
  /**
   * Serves the endpoint on Amp's port for the relay protocol (the mesh's guest view: it only answers, so no reach) and
   * advertises the protocol while it serves, beside any other service's (MeshHost::AdvertiseProtocols; nothing when
   * the role did not start).
   */
  Roe<void> Serve();
  /** Withdraws the protocol, unbinds and stops the role. Idempotent. */
  void Stop();

  bool Started() const { return started_; }
  bool Serving() const { return endpoint_.Serving(); }
  /** The certificate read at Start; null when none is set. */
  const core::RelayCertificate* Certificate() const { return certificate_.get(); }
  /** This relay's PeerId (its transport key's): the audience of every signed call. */
  const std::string& Audience() const { return audience_; }
  /** The relay's owner, from its certificate's `owner` entry; none when it names none. */
  const std::optional<std::string>& Owner() const { return owner_; }
  /** Who is registered here, for the services it serves (their callers' keys, who takes mail); null until Start. */
  const RelayRegistrations* Registrations() const { return registrations_.get(); }
  RelayRegistrations* Registrations() { return registrations_.get(); }
  /**
   * It holds the signing key its certificate certifies (`<work_dir>/signing.seed`), so it can sign its owner's
   * provider receipts (pp-specs PROVIDER_RECEIPT.md); it issues them once the owner's card lists it in `owned_relays`.
   */
  bool SignsReceipts() const { return signs_receipts_; }
  /** Why the role ended on its own; none while it runs (or when it did not start). */
  std::optional<std::string> Failure() const;

  /**
   * The account's standing now, for the services that keep things for accounts (the store): the owner is active;
   * else registered and, on a priced relay, with paid time (or from before the price) is active, registered on an
   * admission whose payment is not yet final is admitted; anyone else is not active, a registration the owner revoked
   * (collect-only) too. Not active until Start.
   */
  RelayStanding StandingOf(const std::string& account_id) const;
  /** Accounts registered here, the owner included (the owner's status page, home-node HN006); none until Start. */
  std::optional<int64_t> CountRegistrations() const;
  /**
   * RelayRegistrations::HeldDevices' PeerIds: empty until Start (or on a relay that is not on); none when the
   * registrations could not be read. Read again only when they changed (RelayRegistrations::Stale): the set read last
   * is kept, so a call with no change costs no store read.
   */
  std::optional<std::vector<std::string>> HeldDevicePeerIds() const;

  /**
   * What the relay enforces, for `offers`' `limits` (RP009) and `offer-set`'s check (RP010): each service it serves
   * sets its own while it runs, and clears them when it stops. Null until Start.
   */
  const std::shared_ptr<RelayLimitsNow>& Limits() const { return limits_; }
  /** The relay's grace period (`node.relay.grace_days`), in seconds; 0 until Start. */
  uint64_t GraceS() const { return limits_ ? limits_->GraceS() : 0; }
  /** When the relay ends, from its provider's end notice (Unix ms); none without one, or with no owner. */
  std::optional<int64_t> EndsAt() const;

  /** What the owner's status page says of payment (projects/relay-payment § 4): a relay with an owner only. */
  struct PaymentView {
    /** The offer in force to friends: its price a month in minor units (0: free, or no offer) and its currency. */
    uint64_t price_minor = 0;
    std::string currency;
    /** The network its `pay_to` names (empty: free, or none named). */
    std::string network;
    /** The networks the relay knows (RP003), each with whether the watcher can count payments on it and why not. */
    struct Network {
      std::string id;
      bool available = true;
      std::string reason;
    };
    std::vector<Network> networks;
  };
  /** None on a relay without an owner (it takes no offer). */
  std::optional<PaymentView> Payment() const;

  /**
   * While it can be claimed (started with no certificate, `transport_typed` given, no claim taken): the claim code a
   * home node shows (CLAIM.md § The claim code), with its live secret, made or renewed as needed (30 minutes, once,
   * memory only), and the node's advertised addresses. None otherwise.
   */
  std::optional<std::string> ClaimCode(core::RelayLinkForm form = core::RelayLinkForm::kText);
  /** When the claim code's secret ends (Unix ms); 0 when there is none. */
  int64_t ClaimCodeEnds() const;
  /**
   * True once after a claim took (its certificate is installed): restart the relay (Stop, Start, Serve) to serve as the
   * claimed relay, with its owner and registrations.
   */
  bool TakeClaimed();

private:
  bool started_ = false;
  bool signs_receipts_ = false;
  mesh::MeshHost* mesh_ = nullptr;
  Options options_;
  RelayCallRouter calls_;
  /** Where the endpoint's port comes from: wired to `mesh_` while serving (the endpoint serves nothing else). */
  RelayEndpoint endpoint_;
  /** The relay protocol in the node's advertisement, while the endpoint serves. */
  mesh::MeshRegistration advertised_;
  std::shared_ptr<const core::RelayCertificate> certificate_;
  std::shared_ptr<RelayClaim> claim_;
  std::optional<std::string> owner_;
  std::string audience_;
  // Shared: a call still running after Stop holds what it uses (RelayEndpoint).
  std::shared_ptr<RelayRegistrations> registrations_;
  /** HeldDevicePeerIds' last read, under held_mu_; none: not read since Start. */
  mutable std::mutex held_mu_;
  mutable std::optional<RelayRegistrations::HeldDeviceSet> held_;
  std::shared_ptr<RegistrationStore> registration_store_;
  std::shared_ptr<PaymentStore> payment_store_;
  std::shared_ptr<RelayLimitsNow> limits_;
  std::unique_ptr<RelayOffers> offers_;
  std::shared_ptr<PaymentWatcher> payment_watcher_;
  std::shared_ptr<RelayPayments> payments_;
  Periodic upkeep_;
  ScopedMetricsCollector metrics_;
  ScopedMetricsCollector payment_metrics_;
};

} // namespace pp::node::relay
