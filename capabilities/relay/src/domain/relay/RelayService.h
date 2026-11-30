#pragma once

#include "domain/relay/RelayCalls.h"
#include "domain/relay/RelayEndpoint.h"
#include "domain/relay/RelaySettings.h"
#include "lib/net/certificate/RelayCertificate.h"
#include "mesh/host/MeshHost.h"
#include "common/Error.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "common/PbrCompat.h"
#include "common/MeshAlias.h"

/**
 * The relay capability (projects/node-services SV007; node-relay NR001). A node service's code is in its own
 * namespace, pbr::<service>: the symbol check that keeps a build's services out of the other build is made from the
 * service's name (apps/node/CMakeLists.txt), so moving a service between pp-node and pp-node-plus renames nothing here.
 */
namespace pbr::relay {

/**
 * The relay role: with it on, this pp-node-plus is a relay, a serving endpoint of its owner that accounts register
 * with (pp-specs contracts/relay § Names). It serves the relay protocol over Amp (`/pp/rpc/relay/1.0.0`) and proves
 * who it is with its certificate (`relay_identity`); registration, invites and offers follow (NR3). The services it
 * serves (the mailbox, …) are capabilities of their own that add their calls while it starts.
 *
 * Lifecycle, once the mesh is up: Start (prepares, adds the role's own calls), each service's Start (adds its calls to
 * Calls()), Serve (binds the endpoint and advertises the protocol). Stop, after the services, before MeshHost::Stop.
 */
class RelayService {
public:
  struct Options {
    /** The role's own directory (registrations, invites): `<profile dir>/relay`. Nothing is written there yet. */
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
  /** Binds the endpoint and advertises the protocol (nothing when the role did not start). */
  Roe<void> Serve();
  /** Withdraws the protocol, unbinds and stops the role. Idempotent. */
  void Stop();

  bool Started() const { return started_; }
  bool Serving() const { return endpoint_.Serving(); }
  /** The certificate read at Start; null when none is set. */
  const RelayCertificate* Certificate() const { return certificate_.get(); }
  /** Why the role ended on its own; none while it runs (or when it did not start). */
  std::optional<std::string> Failure() const;

private:
  void Advertise(std::vector<std::string> protocols);

  bool started_ = false;
  mesh::MeshHost* mesh_ = nullptr;
  Options options_;
  RelayCallRouter calls_;
  RelayEndpoint endpoint_;
  std::shared_ptr<const RelayCertificate> certificate_;
};

} // namespace pbr::relay
