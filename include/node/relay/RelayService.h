#pragma once

#include "node/relay/RelayCalls.h"
#include "node/relay/Periodic.h"
#include "node/relay/RelayEndpoint.h"
#include "node/relay/RelayRegistrations.h"
#include "node/relay/RelaySettings.h"
#include "core/net/certificate/RelayCertificate.h"
#include "mesh/connectivity/MeshConnectivity.h"
#include "mesh/host/MeshHost.h"
#include "common/Error.h"
#include "common/metrics/MetricsRegistry.h"

#include <cstdint>
#include <functional>
#include <memory>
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

/**
 * The relay role: with it on, this pp-node-plus is a relay, a serving endpoint of its owner that accounts register
 * with (pp-specs contracts/relay § Names). It serves the relay protocol over Amp (`/pp/rpc/relay/1.0.0`) and proves
 * who it is with its certificate (`relay_identity`), and admits accounts: its owner (the certificate's `owner`) and
 * whoever the owner invites (RelayRegistrations; NR008). The services it serves (the mailbox, …) are capabilities of
 * their own that add their calls while it starts.
 *
 * Lifecycle, once the mesh is up: Start (prepares, adds the role's own calls), each service's Start (adds its calls to
 * Calls()), Serve (wires its connectivity to the mesh, serves the endpoint on its port and advertises the protocol).
 * Stop, after the services, before MeshHost::Stop: the port and the connectivity hold the mesh's runtime.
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
    /**
     * Sets this role's protocols in the node's advertisement (the node combines them with the ledger role's, since
     * MeshHost::SetAppProtocols replaces the whole list). Empty: MeshHost::SetAppProtocols directly.
     */
    std::function<void(std::vector<std::string>)> advertise;
    /** Epoch milliseconds, for reading the certificate; empty: the system clock. */
    std::function<int64_t()> clock;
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
   * Serves the endpoint on the mesh's port for the relay protocol (its own MeshConnectivity, wired to the mesh) and
   * advertises the protocol (nothing when the role did not start).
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

private:
  void Advertise(std::vector<std::string> protocols);
  /** The connectivity's teardown while the mesh runs: its port detached, its objects reset. */
  void Unwire();

  bool started_ = false;
  bool signs_receipts_ = false;
  mesh::MeshHost* mesh_ = nullptr;
  Options options_;
  RelayCallRouter calls_;
  /** Where the endpoint's port comes from: wired to `mesh_` while serving (the endpoint serves nothing else). */
  std::unique_ptr<mesh::MeshConnectivity> connectivity_;
  RelayEndpoint endpoint_;
  std::shared_ptr<const core::RelayCertificate> certificate_;
  std::optional<std::string> owner_;
  std::string audience_;
  std::unique_ptr<RelayRegistrations> registrations_;
  std::shared_ptr<RegistrationStore> registration_store_;
  Periodic upkeep_;
  ScopedMetricsCollector metrics_;
};

} // namespace pp::node::relay
