#pragma once

#include "core/base/Secret.h"

#include "core/crypto/ProfileSecretsEngine.h"
#include "app/NodeConfig.h"
#include "core/product/os/OsDirLock.h"
#include "core/people/IdentityStore.h"
#include "common/runtime/AppRuntime.h"
#include "common/Error.h"
#include "mesh/host/MeshHost.h"

#include <memory>
#include <string>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

struct NodeBootstrapOptions {
  int argc = 0;
  char** argv = nullptr;
  SecretText pin;
  std::string profile_override;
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
};

/**
 * The node's profile, opened and unlocked but not run: config, the data root's lock, the profile, the PIN unlock and
 * the identity (no mesh, no runtime). What `pp-node operator …` needs: the node's keys, with the node stopped (the lock
 * says so when it is not).
 */
Roe<NodeBootstrapResult> OpenPpNodeProfile(const NodeBootstrapOptions& options);

/** Headless node bootstrap: OpenPpNodeProfile, then the Amp mesh and dial-back. */
Roe<NodeBootstrapResult> BootstrapPpNode(const NodeBootstrapOptions& options);

} // namespace pp::node
