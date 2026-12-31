#include "app/NodeBootstrap.h"

#include "app/NodeChild.h"
#include "app/NodeConfigLoad.h"

#include "core/base/EnvRead.h"
#include "core/product/AppVersion.h"
#include "core/runtime/AppRuntimeMeshExecutors.h"
#include "core/product/os/OsThreadName.h"
#include "app/NodeEnvOverlay.h"
#include "app/NodeKeptPin.h"
#include "app/NodeOutward.h"
#include "app/NodeReach.h"
#include "app/NodeReset.h"
#include "core/product/DeploymentProfile.h"

#include "core/crypto/CryptoUtil.h"
#include "core/crypto/PinResolver.h"
#include "core/crypto/ProfileSecretsEngine.h"
#include "core/product/AppPaths.h"
#include "core/product/MeshRole.h"
#include "core/product/ProfileRegistry.h"
#include "core/product/ProfileManifest.h"
#include "core/tls/ContentSha256Policy.h"
#include "core/tls/RelayClientHeader.h"
#include "core/product/Platform.h"
#include "core/net/ClientCompat.h"
#include "common/runtime/AppRuntime.h"
#include "common/runtime/AppRuntime.h"
#include "common/LogText.h"
#include "common/Logger.h"

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <utility>
#include "node/Names.h"
#include "node/hosting/NodeMeshServices.h"
#include "mesh/host/MeshIdentityConfig.h"
#include "crypto/Secret.h"

namespace pp::node {
using namespace ::pp::core;

namespace {

constexpr char kNodeDataDirName[] = "pp-node";
constexpr char kDataLockFileName[] = "pp-node.lock";

/**
 * Releases a profile's keys (ReleaseProfileKeys) when it goes, unless dismissed. A failed open or start holds one from
 * the moment the identity is the vault's consumer, so every way out of it, present or added later, lets go; the success
 * hands the profile out and dismisses it. Made after the engine's and the identity's owners, so it runs before they go.
 */
class ProfileKeysGuard {
public:
  ProfileKeysGuard(ProfileSecretsEngine* secrets, IdentityStore* identity) : secrets_(secrets), identity_(identity) {}
  ~ProfileKeysGuard() { ReleaseProfileKeys(secrets_, identity_); }
  ProfileKeysGuard(const ProfileKeysGuard&) = delete;
  ProfileKeysGuard& operator=(const ProfileKeysGuard&) = delete;

  void Dismiss() {
    secrets_ = nullptr;
    identity_ = nullptr;
  }

private:
  ProfileSecretsEngine* secrets_;
  IdentityStore* identity_;
};

} // namespace

Roe<NodeDataDir> OpenPpNodeDataDir(const NodeBootstrapOptions& options) {
  // Only a file named for it (--config / PP_CONFIG): never the desktop app's of the same user.
  auto config = LoadNodeConfig(options.argc, options.argv);
  if (!config) {
    return MarkStartRefusal(NodeStartRefusal::kConfig, config.error());
  }

  ApplyPpNodeConfigEnvOverlays(*config);
  const auto amp_udp_port_env = ReadAmpUdpPortEnv(pp::core::EnvOrNull("PP_NODE_AMP_UDP_PORT"));
  if (!amp_udp_port_env) {
    return MarkStartRefusal(NodeStartRefusal::kConfig, amp_udp_port_env.error());
  }
  if (*amp_udp_port_env) {
    config->mesh.amp_udp_port = **amp_udp_port_env;
  }
  // The two settings for what the node does outward (home-node HN009): over the old names, before the mesh's defaults.
  auto ask = ReadNodeOutwardAsk(config->node, std::getenv("PP_NODE_HELPERS"), std::getenv("PP_NODE_LISTED"));
  if (!ask) {
    return MarkStartRefusal(NodeStartRefusal::kConfig, ask.error());
  }
  const char* old_publish = std::getenv("PP_NODE_MESH_PUBLISH");
  std::vector<std::string> outward_warnings;
  auto outward = ApplyNodeOutward(*ask, config->mesh, old_publish != nullptr && *old_publish != '\0', outward_warnings);
  if (!outward) {
    return MarkStartRefusal(NodeStartRefusal::kConfig, outward.error());
  }
  for (const std::string& warning : outward_warnings) {
    logging::getLogger("pp-node").warning << warning;
  }
  for (const std::string& error : outward->errors) {
    logging::getLogger("pp-node").error << error;
  }
  // The relay it registers at proves the relay id its address names: the compiled prod relay's.
  DefaultNodeRegistrationRelayId(config->registration, BackendRelayBaseUrlFor(CompiledDefaultOrigin()),
                                 CompiledDefaultRelayId());
  SetSendContentSha256(config->relay_content_sha256);
  // Every relay call names this build: its registration, heartbeat and directory calls.
  SetRelayClientHeader(RelayClientHeaderValue("pp-node", AppVersionString(), Platform::OsName()));
  config->mesh.node_enabled = true;
  NormalizeMeshConfig(config->mesh);
  FinishNodeOutward(*outward, config->mesh);
  config->outward = std::move(*outward);
  // Walking in the DHT for askers (pp-cpp-mesh docs/DHT.md § 8.2): unset, a node that takes part helps.
  auto dht_help = ReadNodeDhtHelpConfig(
      config->node, [](const char* name) { return std::getenv(name); }, config->mesh.capabilities.dht);
  if (!dht_help) {
    return MarkStartRefusal(NodeStartRefusal::kConfig, dht_help.error());
  }
  config->dht_help = *dht_help;
  auto media_strangers =
      MediaRelayStrangersWithEnv(config->media_relay_strangers, std::getenv("PP_NODE_MEDIA_RELAY_STRANGERS"));
  if (!media_strangers) {
    return MarkStartRefusal(NodeStartRefusal::kConfig, media_strangers.error());
  }
  config->media_relay_strangers = *media_strangers;

  // A data root of its own by default, never the desktop app's; a deployment names its volume.
  AppPaths::DataDir(config->data_dir.empty()
                        ? (std::filesystem::path(AppPaths::DataDir()).parent_path() / kNodeDataDirName).string()
                        : config->data_dir);

  // One node per data folder at a time (projects/node-relay NR001): a second process would run the same identity twice
  // and write the same sealed files. The OS drops the lock when the process ends, a crash included.
  std::error_code mkdir_error;
  std::filesystem::create_directories(AppPaths::DataDir(), mkdir_error);
  const std::string lock_file = (std::filesystem::path(AppPaths::DataDir()) / kDataLockFileName).string();
  auto data_lock = os::OsDirLock::Acquire(lock_file);
  if (!data_lock) {
    if (data_lock.error().message.find(os::OsDirLock::kHeldElsewhere) != std::string::npos) {
      return MarkStartRefusal(NodeStartRefusal::kInUse,
                              Error("another pp-node is running on " + AppPaths::DataDir() + " (" + lock_file +
                                    "); stop it first, or ask it with curl …/status instead of --status"));
    }
    return data_lock.error();
  }
  NodeDataDir opened;
  opened.lock = std::move(*data_lock);
  opened.config = std::move(*config);
  return opened;
}

Roe<std::string> ResetPpNodeData(const NodeBootstrapOptions& options) {
  auto opened = OpenPpNodeDataDir(options);
  if (!opened) {
    return opened.error();
  }
  const std::string data_dir = AppPaths::DataDir();
  return ResetNodeData(data_dir, KeptPinPath(data_dir), ResetFilePath(data_dir), kDataLockFileName);
}

Roe<NodeBootstrapResult> OpenPpNodeProfile(const NodeBootstrapOptions& options) {
  auto opened = OpenPpNodeDataDir(options);
  if (!opened) {
    return opened.error();
  }
  auto data_lock = std::move(opened->lock);
  auto config = std::move(opened->config);

  // The reset (HN003): asked by the box, not the PIN; the node then starts as a new one.
  if (const std::string reset_file = ResetFilePath(AppPaths::DataDir());
      const auto why = ResetAsked(AppPaths::DataDir(), reset_file)) {
    auto aside = ResetNodeData(AppPaths::DataDir(), KeptPinPath(AppPaths::DataDir()), reset_file, kDataLockFileName);
    if (!aside) {
      return Error("reset asked by " + *why + " failed: " + aside.error().message);
    }
    logging::getLogger("pp-node").warning << "reset asked by " << *why << ": the node's data and kept PIN moved to "
                                          << *aside << "; it starts as a new node";
  }

  auto registry = ProfileRegistry::Load(AppPaths::DataDir());
  if (!registry) {
    return registry.error();
  }
  // A node's profile from before the network layout keeps its identity (its PeerId): converted in place, once.
  if (auto converted = registry->ConvertOldFormatProfilesToNode(); !converted) {
    return converted.error();
  }
  const std::string backend_id(profile_network::kNode);
  if (auto selected =
          options.profile_override.empty()
              ? registry->SelectProfileForBackend(backend_id, profile_network::kNode)
              : registry->SelectProfileByLabel(options.profile_override, backend_id, profile_network::kNode);
      !selected) {
    return selected.error();
  }

  const std::string profile_data_dir = registry->ActiveProfileDataDir();
  if (const ProfileManifestRead manifest = ReadProfileManifest(profile_data_dir);
      manifest.state != ProfileManifestState::kCurrent || manifest.network != profile_network::kNode) {
    return Error("pp-node does not open profile '" + registry->ActiveProfileId() + "': not a node profile");
  }
  AppPaths::EnsureDirs(profile_data_dir);

  // `--pin`, then PP_PIN, then the kept PIN file (HN004); else first-run mode asks for it below, once the vault is open.
  const std::string kept_path = KeptPinPath(AppPaths::DataDir());
  std::string pin_file;
  std::optional<SecretText> pin;
  if (auto given = PinResolver::Resolve(options.pin.Reveal())) {
    pin = std::move(*given);
  } else {
    auto kept = ReadKeptPin(kept_path);
    if (!kept) {
      return kept.error();
    }
    if (kept->has_value()) {
      pin = std::move(**kept);
      pin_file = kept_path;
    } else if (!options.ask_pin) {
      return MarkStartRefusal(NodeStartRefusal::kPin,
                              Error("Profile PIN required via --pin, PP_PIN, or the kept PIN file " + kept_path));
    }
  }

  auto secrets = std::make_unique<ProfileSecretsEngine>();
  if (auto initialized = secrets->Initialize(profile_data_dir); !initialized) {
    return initialized.error();
  }

  auto identity = std::make_unique<IdentityStore>(profile_data_dir, registry->ActiveProfileId());
  // Its registration slot is its backend's: moved out of identity.enc at the next save.
  identity->SetBackend((std::filesystem::path(profile_data_dir) / "backends" / backend_id).string(), backend_id);
  secrets->RegisterDekConsumer(identity.get());
  // Every way out but the success lets go of the keys. After both owners, so it runs before either goes; before this
  // the vault is only made, not unlocked: nothing to let go.
  ProfileKeysGuard keys(secrets.get(), identity.get());

  if (pin) {
    if (auto unlocked = secrets->Unlock(*pin); !unlocked) {
      // Only the vault's "wrong PIN" is the PIN's: a vault it cannot read is not one to answer with the PIN again.
      return IsWrongPinError(unlocked.error()) ? MarkStartRefusal(NodeStartRefusal::kPin, unlocked.error())
                                               : unlocked.error();
    }
  } else {
    // First-run mode. Kept before the vault opens with it: a new vault is made with this PIN, so a PIN that could not
    // be kept must not make one. A PIN the vault refuses is not kept.
    const KeptPinPlace place{kept_path, KeptPinInsideDataDir(kept_path, AppPaths::DataDir())};
    const auto try_pin = [&](const SecretText& candidate) -> Roe<void> {
      if (auto kept = KeepPin(kept_path, candidate); !kept) {
        return kept.error();
      }
      if (auto unlocked = secrets->Unlock(candidate); !unlocked) {
        std::error_code ignored;
        std::filesystem::remove(kept_path, ignored);
        return unlocked.error();
      }
      return {};
    };
    auto asked = options.ask_pin(!secrets->HasVault(), place, try_pin);
    if (!asked) {
      return asked.error();
    }
    pin_file = kept_path;
  }

  if (const char* seed_hex = std::getenv("PP_NODE_IDENTITY_SEED"); seed_hex != nullptr && seed_hex[0] != '\0') {
    auto seed_bytes = HexToBytes(seed_hex);
    if (!seed_bytes) {
      return MarkStartRefusal(NodeStartRefusal::kConfig,
                              Error("PP_NODE_IDENTITY_SEED is not valid hex: " + seed_bytes.error().message));
    }
    // Its only refusal is a seed too short: the setting's value.
    if (auto set_seed = identity->SetIdentitySeed(std::move(*seed_bytes)); !set_seed) {
      return MarkStartRefusal(NodeStartRefusal::kConfig, Error("PP_NODE_IDENTITY_SEED: " + set_seed.error().message));
    }
  }

  if (auto loaded = identity->LoadOrCreate(); !loaded) {
    return loaded.error();
  }

  NodeBootstrapResult result;
  result.data_lock = std::move(data_lock);
  result.config = std::move(config);
  result.data_dir = AppPaths::DataDir();
  result.profile_data_dir = profile_data_dir;
  result.profile_id = registry->ActiveProfileId();
  result.config_path = NodeConfigPath(options.argc, options.argv);
  result.pin_file = std::move(pin_file);
  keys.Dismiss(); // handed out: its holder closes it (CloseNodeProfile)
  result.secrets = std::move(secrets);
  result.identity = std::move(identity);
  return result;
}

void ReleaseProfileKeys(ProfileSecretsEngine* secrets, IdentityStore* identity) {
  if (identity) {
    if (secrets) {
      secrets->UnregisterDekConsumer(identity);
    }
    identity->ClearDek(); // the vault's Shutdown wipes only the consumers still registered
  }
  if (secrets) {
    secrets->Shutdown();
  }
}

NodeBootstrapResult::~NodeBootstrapResult() {
  if (mesh && connectivity) { // as ShutdownNode: the connectivity's callbacks read the mesh
    connectivity->InvalidateAsyncOps();
    mesh->Stop();
  }
}

void CloseNodeProfile(NodeBootstrapResult& opened) {
  if (opened.identity) {
    opened.identity->Flush();
  }
  ReleaseProfileKeys(opened.secrets.get(), opened.identity.get());
}

Roe<NodeBootstrapResult> BootstrapPpNode(const NodeBootstrapOptions& options) {
  auto log = logging::getLogger("pp-node");
  auto opened = OpenPpNodeProfile(options);
  if (!opened) {
    return opened.error();
  }
  NodeBootstrapResult result = std::move(*opened);
  const NodeConfig* config = &result.config;
  IdentityStore* identity = result.identity.get();
  ProfileSecretsEngine* secrets = result.secrets.get();
  ProfileKeysGuard keys(secrets, identity); // a failed start lets go of the keys

  AppRuntimeConfig runtime = AppRuntimeConfig{};
  runtime.name_thread = os::SetCurrentThreadName;
  AppRuntime::Initialize(runtime);

  mesh::MeshHostConfig mesh_cfg;
  // The host signs for the device through one signer holding the private key once, wiped when the host lets it go
  // (pp-cpp-mesh v16.1.0): no config the mesh keeps holds the key's bytes. Keys that are not usable fail the start of
  // a mesh that is on, as before; a mesh that is off reads no key.
  if (config->mesh.mesh_enabled) {
    auto priv = identity->GetDeviceMlDsaPrivateKey();
    auto pub = identity->GetDeviceMlDsaPublicKey();
    if (priv && pub) {
      auto signing = mesh::MeshIdentityConfig::FromSecretKey(crypto::SecretBytes::Take(std::move(*priv)), *pub);
      if (!signing) {
        log.error << "mesh start failed: the device keys are not usable: " << signing.error().message;
        AppRuntime::Shutdown();
        return signing.error();
      }
      mesh_cfg.host = std::move(*signing);
    } else if (priv) {
      crypto::WipeWhole(*priv);
    }
  }
  // Org seed: circuit / media_relay / DHT hosted per capability, directory always.
  ApplyNodeHosting(mesh_cfg, config->mesh, ResolveMeshRole(config->mesh) == MeshRole::Node);
  // A node serves others: said, not left for the mesh to infer from what it hosts. Its preset — the link table, Amp's
  // budgets, the lane's turn budget — is the serving node's.
  mesh_cfg.role = mesh::MeshRole::ServingNode;
  // It climbs the mesh's reach ladder on the mesh's schedule (every 30 min, sooner to renew a router mapping, and on
  // network changes): reached at its own address, else mapped on the router (PCP, NAT-PMP, UPnP-IGD; tried only when
  // its own address is not reached), else parked on public nodes (pp-cpp-mesh home-reach HR001–HR004; home-node hn5).
  mesh_cfg.start_reachability_probe = true;
  mesh_cfg.router_mapping = true;
  mesh_cfg.mesh_enabled =
      config->mesh.mesh_enabled && mesh_cfg.host.device_signer && mesh_cfg.host.device_ml_dsa_public_key;
  const std::optional<uint16_t> amp_udp_port = AmpUdpPortFor(config->mesh.amp_udp_port);
  if (!amp_udp_port) {
    const std::string why = "mesh.amp_udp_port " + std::to_string(config->mesh.amp_udp_port) + " is not a UDP port";
    log.error << "mesh start failed: " << why;
    AppRuntime::Shutdown();
    return Error(why);
  }
  mesh_cfg.amp_udp_port = *amp_udp_port;
  mesh_cfg.bootstrap_peers = config->mesh.bootstrap_peers;
  mesh_cfg.advertise_multiaddrs = config->mesh.advertise_multiaddrs;

  auto mesh = std::make_unique<mesh::MeshHost>(AppRuntimeMeshExecutors(), MetricsRegistry::Global());
  if (auto started = mesh->Start(mesh_cfg); !started) {
    log.error << "mesh start failed: " << (mesh->LastError().empty() ? started.error().message : mesh->LastError());
    AppRuntime::Shutdown();
    return started.error();
  }
  if (mesh_cfg.mesh_enabled) {
    if (mesh->LocalPeerId().empty()) {
      log.error << "amp stack failed: " << mesh->AmpLastError();
      AppRuntime::Shutdown();
      return Error(mesh->AmpLastError().empty() ? "amp stack failed" : mesh->AmpLastError());
    }
    log.info << "amp stack listen=" << ::pp::logging::LogAddress(mesh->AmpListenMultiaddr());
    // The relayed rung parks through this (the mesh parks a serving node only where its owner wired reach): the hop
    // policy names the helpers to park on; the run loop pushes it again as their addresses change.
    result.connectivity = std::make_unique<mesh::MeshConnectivity>();
    result.connectivity->SetDeps({.mesh = [host = mesh.get()]() { return host; }});
    result.connectivity->SetHopPolicy(NodeHopPolicy(mesh->EffectiveSeeds()));
    result.connectivity->Wire();
    // Before the DHT, which reads its reach record (pp-cpp-mesh docs/DHT.md § 4.2): a peer held down is passed over at
    // the addresses its dials failed at until its retry time, and leaves the routing table once gone.
    // It asks only its helpers to look others up, and nobody without them (home-node HN009).
    StartOrgSeedServices(
        *mesh, *identity, config->mesh, ResolveMeshRole(config->mesh) == MeshRole::Node, AppVersionString(),
        HelperPeerIds(config->outward),
        NodeDhtHelp{
            .help = config->dht_help.help,
            .limits = config->dht_help.limits,
            .priority = [known = result.known_askers](const std::string& asker) { return known->Priority(asker); }},
        NodeDhtReach{.facts = [connectivity = result.connectivity.get()](
                                  const std::string& peer_id) { return connectivity->ReachFacts(peer_id); }},
        config->media_relay_strangers);
  } else {
    log.warning << "mesh disabled (mesh_enabled=false); peer mesh underlay off";
  }

  result.mesh = std::move(mesh);

  const std::string peer_id = result.mesh->LocalPeerId(); // empty while Amp is down
  // CS029/CS031: the node's own address is written by its kind (whole when it publishes it, as a seed in the
  // directory does) and its peer id shortened; the status page shows both whole (a screen is not a log).
  const std::string listen = [&]() -> std::string {
    if (!result.mesh) {
      return "(none)";
    }
    const auto advertised = result.mesh->AdvertisedListenMultiaddrs();
    if (!advertised.empty()) {
      return ::pp::logging::LogAddress(advertised.front(), result.config.mesh.mesh_publish
                                                               ? ::pp::logging::Published::kYes
                                                               : ::pp::logging::Published::kNo);
    }
    return result.mesh->AmpListenMultiaddr().empty() ? std::string("(none)")
                                                     : ::pp::logging::LogAddress(result.mesh->AmpListenMultiaddr());
  }();
  log.info << "pp-node listening on " << listen
           << (peer_id.empty() ? std::string() : (" peer=" + ::pp::logging::LogId(peer_id))) << " underlay=amp"
           << " circuit-relay=" << (result.config.mesh.capabilities.circuit_relay ? "on" : "off")
           << " media-relay=" << (result.config.mesh.capabilities.media_relay ? "on" : "off")
           << " dht=" << (result.config.mesh.capabilities.dht ? "on" : "off");
  keys.Dismiss(); // running: ShutdownNode closes it
  return result;
}

} // namespace pp::node
