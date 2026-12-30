#pragma once

#include "core/base/Secret.h"

#include "core/crypto/ProfileSecretsEngine.h"
#include "app/NodeConfig.h"
#include "app/NodeKeptPin.h"
#include "core/product/os/OsDirLock.h"
#include "core/people/IdentityStore.h"
#include "common/runtime/AppRuntime.h"
#include "common/Error.h"
#include "mesh/connectivity/MeshConnectivity.h"
#include "mesh/host/MeshHost.h"
#include "node/hosting/NodeMeshServices.h"

#include <functional>
#include <memory>
#include <string>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

struct NodeBootstrapOptions {
  /** Tries a PIN the page was given: keeps it and opens the vault with it, or says why not. */
  using TryPinFn = std::function<Roe<void>(const SecretText& pin)>;
  /**
   * First-run mode (projects/home-node HN003): asks for the PIN when none was given or kept, until `try_pin` takes one.
   * `new_pin`: no vault yet (the PIN is set, asked twice); else the kept PIN was lost (asked once). Unset: no PIN
   * fails the start, as on a server.
   */
  using AskPinFn = std::function<Roe<SecretText>(bool new_pin, const KeptPinPlace& place, const TryPinFn& try_pin)>;

  int argc = 0;
  char** argv = nullptr;
  SecretText pin;
  std::string profile_override;
  AskPinFn ask_pin;
};

struct NodeBootstrapResult {
  /**
   * The data root's lock (`<data dir>/pp-node.lock`), held for the process's life: one node per data folder at a time.
   * First, so it is released last.
   */
  std::unique_ptr<os::OsDirLock> data_lock;
  NodeConfig config;
  std::string data_dir;
  std::string profile_data_dir;
  std::string profile_id;
  /** The config file loaded (`--config` / PP_CONFIG); empty: defaults and env overlays only. */
  std::string config_path;
  /** The kept PIN file the PIN came from (NodeKeptPin.h); empty: it came from `--pin` or PP_PIN. */
  std::string pin_file;
  /** Node-owned profile vault / DEK service (holds identity DEK consumer). */
  std::unique_ptr<ProfileSecretsEngine> secrets;
  std::unique_ptr<IdentityStore> identity;
  /** Shared Amp mesh host: AmpStack + L4 coordinators + reachability. */
  std::unique_ptr<mesh::MeshHost> mesh;
  /**
   * Reach on `mesh`, wired while Amp runs: what parks the node on its seeds while neither its own address nor a router
   * mapping reaches it (the relayed rung, home-node hn5; NodeHopPolicy). After `mesh`, so it goes first.
   */
  std::unique_ptr<mesh::MeshConnectivity> connectivity;
  /**
   * The askers the DHT knows when it walks for them (pp-cpp-mesh docs/DHT.md § 8.3): empty at start; the run loop sets
   * the devices of the relay's owner and members (RelayService::HeldDevicePeerIds) as they change.
   */
  std::shared_ptr<NodeKnownAskers> known_askers = std::make_shared<NodeKnownAskers>();

  NodeBootstrapResult() = default;
  /**
   * A result let go without ShutdownNode stops `mesh` while `connectivity` is still there: the mesh's DHT reads the
   * connectivity's reach record on its lane (NodeDhtReach), and the members go in reverse order, the connectivity
   * first. After ShutdownNode, nothing is left to stop.
   */
  ~NodeBootstrapResult();
  NodeBootstrapResult(NodeBootstrapResult&&) = default;
  NodeBootstrapResult& operator=(NodeBootstrapResult&&) = default;
};

/**
 * The node's profile, opened and unlocked but not run: config, the data root's lock, the profile, the PIN unlock and
 * the identity (no mesh, no runtime). What `pp-node operator …` needs: the node's keys, with the node stopped (the lock
 * says so when it is not).
 */
Roe<NodeBootstrapResult> OpenPpNodeProfile(const NodeBootstrapOptions& options);

/**
 * Closes what OpenPpNodeProfile opened: the identity is flushed, then the keys are let go (ReleaseProfileKeys: a DEK
 * consumer unregisters before it is destroyed). Whoever holds an opened profile
 * calls it before the result goes, the node's run with its mesh and runtime stopped first; a second call does nothing.
 */
void CloseNodeProfile(NodeBootstrapResult& opened);

/**
 * A profile's keys, let go: the identity leaves the vault's consumers with its DEK wiped, then the vault shuts (wiping
 * its own). CloseNodeProfile is a flush and then this; a failed open or start is this alone, and saves nothing:
 * - a failed load may hold a half-made identity, which must not reach the disk;
 * - after a good LoadOrCreate there is nothing to write: it saved what it changed, and a start only reads the identity.
 * Either may be null; a second call does nothing.
 */
void ReleaseProfileKeys(ProfileSecretsEngine* secrets, IdentityStore* identity);

/** The config (file and env overlays) and the data folder, named and locked: what a start and a reset share. */
struct NodeDataDir {
  std::unique_ptr<os::OsDirLock> lock;
  NodeConfig config;
};
Roe<NodeDataDir> OpenPpNodeDataDir(const NodeBootstrapOptions& options);

/** `pp-node operator reset`: with the node stopped, its data and kept PIN moved aside (NodeReset.h); the folder. */
Roe<std::string> ResetPpNodeData(const NodeBootstrapOptions& options);

/** Headless node bootstrap: OpenPpNodeProfile, then the Amp mesh and dial-back. */
Roe<NodeBootstrapResult> BootstrapPpNode(const NodeBootstrapOptions& options);

} // namespace pp::node
