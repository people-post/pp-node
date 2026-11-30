#pragma once

#include "domain/relay/RelaySettings.h"
#include "mesh/host/MeshHost.h"
#include "common/Error.h"

#include <optional>
#include <string>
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
 * with (pp-specs contracts/relay § Names). NR3 adds the relay protocol's endpoint (`/pp/rpc/relay/1.0.0`), the
 * certificate, registration, invites and offers; the services it serves (the mailbox, …) are capabilities of their own
 * that start only while the role runs.
 *
 * It must not call MeshHost::SetAppProtocols on its own: that replaces the whole list, and the ledger role advertises
 * through it too. NR3 combines them.
 *
 * Lifecycle: Start once the mesh is up; Stop before MeshHost::Stop, after the services it serves.
 */
class RelayService {
public:
  struct Options {
    /** The role's own directory (registrations, invites): `<profile dir>/relay`. Nothing is written there yet. */
    std::string work_dir;
    RelaySettings settings;
  };

  RelayService() = default;
  ~RelayService(); // Stop
  RelayService(const RelayService&) = delete;
  RelayService& operator=(const RelayService&) = delete;

  /** Starts the role on `mesh`'s runtime when its settings enable it (else does nothing). The mesh must be started. */
  Roe<void> Start(mesh::MeshHost& mesh, Options options);
  /** Stops the role. Idempotent. */
  void Stop();

  bool Started() const { return started_; }
  /** Why the role ended on its own; none while it runs (or when it did not start). */
  std::optional<std::string> Failure() const;

private:
  bool started_ = false;
  Options options_;
};

} // namespace pbr::relay
