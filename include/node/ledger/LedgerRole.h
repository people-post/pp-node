#pragma once

#include "mesh/host/MeshHost.h"
#include "common/Error.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "node/Names.h"

/**
 * The ledger capability (capability-repos CR027, node-relay NR001): a node service pp-node links (in both presets) and
 * the desktop app never does. Its code is in pp::node::ledger, which the node builds' symbol checks look for.
 */
namespace pp::node::ledger {
using namespace ::pp::core;

/**
 * pp-node's ledger role (pp-ledger platform-integration pi4): one pp-ledger relay or miner, run on
 * this node's mesh runtime with the node's identity and address, from a work directory of its own
 * (pp-ledger's `config.json`, keys and data — PI003, PI004). The role's thread is its own; it
 * advertises the ledger's protocols on the mesh while their handlers are bound, and withdraws them
 * before they go.
 *
 * Lifecycle: Start once the mesh is up; Stop (stop → join) before MeshHost::Stop.
 */
class LedgerRole {
public:
  enum class Role { Relay, Miner };
  /** "relay" / "miner"; anything else (a beacon is standalone only) is none. */
  static std::optional<Role> RoleNamed(const std::string& name);

  struct Options {
    Role role = Role::Relay;
    /** pp-ledger's work directory (created when missing; its `config.json` is the operator's). */
    std::string work_dir;
    /**
     * Sets this role's protocols in the node's advertisement (the node combines them with the relay role's, since
     * MeshHost::SetAppProtocols replaces the whole list). Empty: MeshHost::SetAppProtocols directly.
     */
    std::function<void(std::vector<std::string>)> advertise;
  };

  LedgerRole();
  ~LedgerRole(); // Stop
  LedgerRole(const LedgerRole&) = delete;
  LedgerRole& operator=(const LedgerRole&) = delete;

  /** Runs the role on `mesh`'s runtime. The mesh must be started and outlive Stop. */
  Roe<void> Start(mesh::MeshHost& mesh, Options options);
  /** Stops the role and joins its thread; the ledger's protocols are withdrawn by then. Idempotent. */
  void Stop();

  /** The ledger's protocol handlers are bound (and advertised). */
  bool Listening() const;
  /** Why the role ended on its own (it does not until stopped, unless it fails); none while it runs. */
  std::optional<std::string> Failure() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace pp::node::ledger
