#include "app/node/NodeAppProtocols.h"
#include "app/node/NodeBootstrap.h"
#include "app/node/NodeCompatFloor.h"
#include "app/node/NodeEnvOverlay.h"
#include "app/node/NodeHeartbeat.h"
#include "app/node/NodeMetrics.h"
#include "app/node/NodeServiceAsks.h"
#include "app/node/NodeMeshPublish.h"
#include "app/node/NodeUpgradeNotice.h"
#include "app/node/StatusHttpProtocol.h"
#include "app/node/StatusHttpServer.h"

#include "foundation/crypto/ProfileSecretsEngine.h"
#include "foundation/crypto/SignedBytes.h"
#include "foundation/crypto/TypedBlob.h"
#include "foundation/platform/PlatformLogDefaults.h"
#include "foundation/platform/DeploymentProfile.h"
#include "common/runtime/AppRuntime.h"
#include "common/Logger.h"
#include "common/Utilities.h"
#include "common/ValueJson.h"
#include "crypto/PeerId.h"
#include "mesh/dht/AmpDhtProtocol.h"
#include "lib/net/HttpClient.h"
#include "lib/net/OrgBackendClientsImpl.h"
#include "lib/net/RegistrationSignPayload.h"
#include "foundation/product/AppVersion.h"
#include "foundation/product/BuildInfo.h"
#include "foundation/product/DevTools.h"
#include "lib/net/certificate/RelayOrigins.h"
#include "lib/net/RelayPins.h"
#include "mesh/reachability/Reachability.h"
#if defined(PP_NODE_HAS_LEDGER)
#include "domain/ledger/LedgerRole.h"
#endif
#if defined(PP_NODE_HAS_RELAY)
#include "domain/relay/RelayOperatorCommand.h"
#include "domain/relay/RelayService.h"
#include "domain/relay/RelaySettings.h"
#endif
#if defined(PP_NODE_HAS_MAILBOX)
#include "domain/mailbox/MailboxService.h"
#include "domain/mailbox/MailboxSettings.h"
#endif

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <iostream>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include "common/PbrCompat.h"

namespace {

std::atomic<bool> g_stop{false};

// Which build this is (projects/node-relay NR001; cmake/PpNodeServices.cmake): its edition (node, plus or custom), the
// services built in, and every service a node can have.
#if !defined(PP_NODE_EDITION)
#define PP_NODE_EDITION "node"
#define PP_NODE_SERVICE_NAMES ""
#define PP_NODE_KNOWN_SERVICE_NAMES ""
#endif
constexpr const char* kEdition = PP_NODE_EDITION;

std::vector<std::string> SplitNames(const std::string& names) {
  std::vector<std::string> out;
  std::size_t start = 0;
  while (start < names.size()) {
    const std::size_t comma = names.find(',', start);
    const std::size_t end = comma == std::string::npos ? names.size() : comma;
    if (end > start) {
      out.push_back(names.substr(start, end - start));
    }
    start = end + 1;
  }
  return out;
}

/** The services built in; and those not, whose data is in the profile (kept, not served: NR001). Set once at start. */
std::vector<std::string> g_services;
std::vector<std::string> g_dormant;

std::vector<std::string> DormantServices(const std::string& profile_data_dir) {
  std::vector<std::string> dormant;
  const std::vector<std::string> built = SplitNames(PP_NODE_SERVICE_NAMES);
  for (const std::string& name : SplitNames(PP_NODE_KNOWN_SERVICE_NAMES)) {
    std::error_code ec;
    if (std::find(built.begin(), built.end(), name) == built.end() &&
        std::filesystem::is_directory(profile_data_dir + "/" + name, ec)) {
      dormant.push_back(name);
    }
  }
  return dormant;
}

std::string JoinNames(const std::vector<std::string>& names) {
  std::string out;
  for (const std::string& name : names) {
    out += (out.empty() ? "" : ",") + name;
  }
  return out.empty() ? "none" : out;
}

void OnSignal(int) {
  g_stop.store(true);
}

const char* EnvOrEmpty(const char* name) {
  const char* v = std::getenv(name);
  return v ? v : "";
}

void PrintUsage(const char* argv0) {
  std::cerr << "Usage: " << argv0 << " [options]\n"
            << "\n"
            << "Headless Brief mesh node (N011). Always Node.\n"
            << "Certify its relay (pp-node-plus): " << argv0 << " operator --help\n"
            << "This build: " << kEdition << ", services: " << JoinNames(SplitNames(PP_NODE_SERVICE_NAMES))
            << " (projects/node-relay NR001)\n"
            << "Precedence: CLI flags → environment → config file → defaults.\n"
            << "\n"
            << "Options:\n"
            << "  --config <path>       Config JSON (or PP_BROWSER_CONFIG). None: defaults + environment\n"
            << "                        (never the desktop app's config of the same user)\n"
            << "  --status              Print reachability JSON and exit (nr ops)\n"
            << "  --status-addr <addr>  HTTP admin bind (default 127.0.0.1:18518).\n"
            << "                       Use 0.0.0.0:18518 (or a host IP) for console/probes.\n"
            << "                       Empty string disables. Env: PP_NODE_STATUS_ADDR\n"
            << "  --status-token <tok>  Optional Bearer token for /healthz, /status and /metrics.\n"
            << "                       Env: PP_NODE_STATUS_TOKEN\n"
            << "  --pin <pin>           Profile PIN (or PP_BROWSER_PIN) — required\n"
            << "  --ledger-role <role>  Run a pp-ledger relay or miner on this node's mesh (relay|miner;\n"
            << "                        or PP_NODE_LEDGER_ROLE)\n"
            << "  --ledger-dir <path>   Its work directory: config.json, keys, data (or PP_NODE_LEDGER_DIR;\n"
            << "                        default <profile data dir>/ledger)\n"
            << "  --profile <label>     Profile label (or PP_NODE_PROFILE)\n"
            << "  --log-level <level>   debug|info|warning|error (or PP_NODE_LOG_LEVEL; default info)\n"
            << "  --debug               Verbose logging (--log-level debug)\n"
            << "  --help                Show this help\n"
            << "\n"
            << "Deploy env (see docs/CONFIGURATION.md):\n"
            << "  PP_NODE_DATA_DIR, PP_NODE_AMP_UDP_PORT, PP_NODE_BOOTSTRAP_PEERS,\n"
            << "  PP_NODE_CAP_CIRCUIT_RELAY, PP_NODE_CAP_MEDIA_RELAY, PP_NODE_CAP_DHT, PP_NODE_DHT_K,\n"
            << "  PP_NODE_CAPACITY_LINKS, PP_NODE_CAPACITY_RESERVATIONS, PP_NODE_CAPACITY_BRIDGES,\n"
            << "  PP_NODE_CAPACITY_GROUP_CALLS,\n"
            << "  PP_NODE_ADVERTISE_MULTIADDRS, PP_NODE_MESH_PUBLISH, PP_NODE_MESH_HEARTBEAT,\n"
            << "  PP_NODE_STATUS_ADDR, PP_NODE_STATUS_TOKEN, PP_NODE_LOG_LEVEL,\n"
            << "  PP_NODE_LEDGER_ROLE, PP_NODE_LEDGER_DIR\n"
            << "\n"
            << "Live status HTTP (long-running mode), e.g.:\n"
            << "  curl -sS http://127.0.0.1:18518/healthz\n"
            << "  curl -sS http://127.0.0.1:18518/status\n"
            << "  curl -sS http://127.0.0.1:18518/metrics   (Prometheus text)\n"
            << "\n"
            << "Drain before maintenance (loopback status bind only; the mesh directory sees the new state):\n"
            << "  curl -sS -X POST -H 'Content-Type: application/json' -d '{\"state\":\"draining\"}' "
               "http://127.0.0.1:18518/control/state\n";
}

/**
 * A server's log: what it runs, where it listens, its roles, its shutdown — INFO by default, unlike
 * the desktop app's quiet WARNING (DefaultRootLogLevel). The ledger role logs through it too.
 */
std::optional<pbr::logging::Level> NodeLogLevel(const std::string& name, const bool debug_mode) {
  if (debug_mode || name == "debug") {
    return pbr::logging::kLevelDebug;
  }
  if (name.empty() || name == "info") {
    return pbr::logging::Level::INFO;
  }
  if (name == "warning") {
    return pbr::logging::Level::WARNING;
  }
  if (name == "error") {
    return pbr::logging::Level::ERROR;
  }
  return std::nullopt;
}

/**
 * The node's pp-ledger role, if asked for (--ledger-role): it runs on the node's mesh runtime and stops
 * before the mesh. Without the ledger in this build (PP_BROWSER_WITH_LEDGER=OFF) asking for one fails.
 */
class LedgerRoleSlot {
public:
  /** Checks the flags before bootstrap; an error is a usage error. */
  pbr::Roe<void> Configure(const std::string& role, std::string dir) {
    if (role.empty()) {
      return {};
    }
#if defined(PP_NODE_HAS_LEDGER)
    role_ = pbr::ledger::LedgerRole::RoleNamed(role);
    if (!role_) {
      return pbr::Error("--ledger-role must be relay or miner (a beacon runs standalone only)");
    }
    dir_ = std::move(dir);
    return {};
#else
    (void)dir;
    return pbr::Error("this pp-node is built without the ledger role (PP_BROWSER_WITH_LEDGER=OFF)");
#endif
  }

  pbr::Roe<void> Start(pbr::NodeBootstrapResult& boot, pbr::NodeAppProtocols& protocols) {
#if defined(PP_NODE_HAS_LEDGER)
    if (!role_) {
      return {};
    }
    pbr::ledger::LedgerRole::Options options;
    options.role = *role_;
    options.work_dir = dir_.empty() ? boot.profile_data_dir + "/ledger" : dir_;
    options.advertise = protocols.For("ledger");
    return ledger_.Start(*boot.mesh, std::move(options));
#else
    (void)boot;
    (void)protocols;
    return {};
#endif
  }

  /** Why the role ended on its own; none while it runs (or when there is none). */
  std::optional<std::string> Failure() const {
#if defined(PP_NODE_HAS_LEDGER)
    return ledger_.Failure();
#else
    return std::nullopt;
#endif
  }

  /** Before the mesh stops. */
  void Stop() {
#if defined(PP_NODE_HAS_LEDGER)
    ledger_.Stop();
#endif
  }

private:
#if defined(PP_NODE_HAS_LEDGER)
  std::optional<pbr::ledger::LedgerRole::Role> role_;
  std::string dir_;
  pbr::ledger::LedgerRole ledger_;
#endif
};

/**
 * The node services this build links (projects/node-relay NR001), but the ledger role (its slot above): each runs on
 * the node's mesh runtime and stops before the mesh. One member per service, under its own PP_NODE_HAS_<SERVICE>, which
 * its library defines: a binary built with the service starts it (cmake/PpNodeServices.cmake). Each has its own
 * settings (`node.<service>.…`). The relay role starts first, and the services it serves (the mailbox) after it.
 */
class NodeServicesSlot {
public:
  pbr::Roe<void> Start(pbr::NodeBootstrapResult& boot, pbr::NodeAppProtocols& protocols) {
    std::string started;
    auto log = pbr::logging::getRootLogger();
#if defined(PP_NODE_HAS_RELAY)
    std::vector<std::string> unknown;
    auto settings = pbr::relay::RelaySettings::Read(
        boot.config.node.getObject("relay"), [](const char* name) -> const char* { return std::getenv(name); },
        &unknown);
    if (!settings) {
      return settings.error();
    }
    for (const std::string& key : unknown) {
      log.warning << "node.relay." << key << " is not a relay setting; ignored";
    }
    log.info << "relay: " << settings->Describe();
    pbr::relay::RelayService::Options relay_options;
    relay_options.work_dir = boot.profile_data_dir + "/relay";
    relay_options.settings = *settings;
    relay_options.advertise = protocols.For("relay");
    if (auto ok = relay_.Start(*boot.mesh, std::move(relay_options)); !ok) {
      return ok;
    }
    if (relay_.Started()) {
      started += " relay";
      if (const pbr::RelayCertificate* certificate = relay_.Certificate()) {
        log.info << "relay: certificate " << certificate->body.sequence << " of " << certificate->relay_id.ToString()
                 << " (served as relay_identity); owner "
                 << relay_.Owner().value_or("none, so it admits no one (pp-node operator self-certify --owner)");
        if (relay_.SignsReceipts()) {
          log.info << "relay: signs its owner's provider receipts once the owner's card lists it in owned_relays";
        } else {
          log.warning << "relay: its signing key is not the one its certificate certifies, so it issues no provider "
                         "receipts (registration answers as before)";
        }
      } else {
        log.warning << "relay: no certificate, so clients cannot pin it yet (pp-node operator --help)";
      }
    }
#endif
#if defined(PP_NODE_HAS_MAILBOX)
    std::vector<std::string> mailbox_unknown;
    auto mailbox_settings = pbr::mailbox::MailboxSettings::Read(
        boot.config.node.getObject("mailbox"), [](const char* name) -> const char* { return std::getenv(name); },
        &mailbox_unknown);
    if (!mailbox_settings) {
      return mailbox_settings.error();
    }
    for (const std::string& key : mailbox_unknown) {
      log.warning << "node.mailbox." << key << " is not a mailbox setting; ignored";
    }
    log.info << "mailbox: " << mailbox_settings->Describe() << (relay_.Started() ? "" : ", runs only on a relay");
    pbr::mailbox::MailboxService::Options mailbox_options;
    mailbox_options.work_dir = boot.profile_data_dir + "/mailbox";
    mailbox_options.settings = *mailbox_settings;
    if (auto ok = mailbox_.Start(relay_, std::move(mailbox_options)); !ok) {
      return ok;
    }
    if (mailbox_.Started()) {
      started += " mailbox";
    }
#endif
#if defined(PP_NODE_HAS_RELAY)
    // Every service has added its calls: the relay serves them now, and advertises its protocol.
    if (auto served = relay_.Serve(); !served) {
      return served;
    }
#endif
    (void)boot;
    (void)protocols;
    log.info << "node services started:" << (started.empty() ? " none" : started);
    return {};
  }

  /** Why a service ended on its own; none while they run (or when this build has none). */
  std::optional<std::string> Failure() const {
#if defined(PP_NODE_HAS_MAILBOX)
    if (auto failed = mailbox_.Failure()) {
      return "mailbox: " + *failed;
    }
#endif
#if defined(PP_NODE_HAS_RELAY)
    if (auto failed = relay_.Failure()) {
      return "relay: " + *failed;
    }
#endif
    return std::nullopt;
  }

  /** Before the mesh stops. */
  void Stop() {
#if defined(PP_NODE_HAS_MAILBOX)
    mailbox_.Stop();
#endif
#if defined(PP_NODE_HAS_RELAY)
    relay_.Stop();
#endif
  }

private:
#if defined(PP_NODE_HAS_RELAY)
  pbr::relay::RelayService relay_;
#endif
#if defined(PP_NODE_HAS_MAILBOX)
  pbr::mailbox::MailboxService mailbox_; // after relay_: destroyed before it
#endif
};

void ShutdownNode(pbr::NodeBootstrapResult& boot) {
  if (boot.mesh) {
    boot.mesh->Stop();
  }
  if (pbr::AppRuntime::IsRunning()) {
    pbr::AppRuntime::Shutdown();
  }
  if (boot.identity) {
    boot.identity->Flush();
    if (boot.secrets) {
      boot.secrets->UnregisterDekConsumer(boot.identity.get());
    }
  }
  if (boot.secrets) {
    boot.secrets->Shutdown();
  }
}

/**
 * The node's relay identity (multi-relay MR007, MR008; SIGNED_FORMATS § 3): the relay it registers at is expected to
 * prove `registration.relay_id` (PP_NODE_REGISTRATION_RELAY_ID; the compiled prod relay's with the compiled URL, whose
 * build certificate is the floor), kept in `relay_pins.json` in its data directory with the highest certificate seen
 * (`relay-identity`, `client-compat`, the build): its transport key's PeerId is the audience. With none named a
 * release build refuses to register there (logged as an ERROR naming the setting) and a developer build pins that
 * relay's first valid certificate, with a warning; the build's placeholder (`pending`) is refused in every build. A
 * relay that serves another relay's certificate, none valid, or one not listing its origin stops the relay calls
 * (registration, heartbeat) — the mesh services keep running — and is logged as an ERROR, until it proves its
 * address again.
 */
std::shared_ptr<pbr::RelayPins> OpenNodeRelayPins(const pbr::NodeBootstrapResult& boot) {
  auto pins = std::make_shared<pbr::RelayPins>(boot.profile_data_dir);
  // A heartbeat or registration answered 426: one clear ERROR per relay, not a failure each period.
  pins->SetOnUpgradeRequired(
      [notice = std::make_shared<pbr::NodeUpgradeNotice>()](const std::string& origin) { notice->Note(origin); });
  const pbr::ServiceEndpointConfig& registration = boot.config.registration;
  std::weak_ptr<pbr::RelayPins> weak = pins;
  pins->SetOnChanged([weak](const std::string& origin) {
    const auto held = weak.lock();
    const auto pin = held ? held->PinFor(origin) : std::nullopt;
    if (pin && pin->Mismatched()) {
      pbr::logging::getLogger("pp-node").error
          << "relay identity mismatch: expected " << pin->relay_id.ToString() << ", "
          << pbr::RelayMismatchName(pin->mismatch)
          << (pin->presented_relay_id.empty() ? std::string() : " " + pin->presented_relay_id.ToString()) << " ("
          << origin << "); relay calls stop (registration.relay_id names the relay)";
    }
  });
  if (registration.base_url.empty()) {
    return pins;
  }
  if (const std::string problem = pbr::NodeRegistrationIdProblem(registration, pbr::kDeveloperRelaysAllowed);
      !problem.empty()) {
    // MR008 item 5: a release build signs nothing for a relay its address names no relay id for (no registration,
    // no heartbeat); the mesh keeps running.
    pbr::logging::getLogger("pp-node").error << problem;
  } else if (registration.relay_id.empty()) {
    pbr::logging::getLogger("pp-node").warning << "registration.relay_id is not set: the relay at "
                                               << registration.base_url
                                               << " is pinned on its first valid certificate (a developer build; set "
                                                  "registration.relay_id or PP_NODE_REGISTRATION_RELAY_ID)";
    pins->SetFirstUse(
        [relay = registration.base_url](const std::string& origin) { return pbr::SameRelay(origin, relay); });
  } else if (const auto relay_id = pbr::RelayId::Parse(registration.relay_id); !relay_id) {
    pbr::logging::getLogger("pp-node").error << "registration.relay_id is not a relay ID: not used";
  } else if (auto expected = pins->Expect(registration.base_url, *relay_id); !expected) {
    pbr::logging::getLogger("pp-node").error << "registration.relay_id not used: " << expected.error().message;
  } else if (registration.relay_id == pbr::CompiledDefaultRelayId() &&
             *pbr::CompiledDefaultRelayCertificate() != '\0') {
    // The build's certificate for the compiled prod relay: the floor, so the node signs offline at start (Q10).
    (void)pins->OfferCertificate(*relay_id, pbr::CompiledDefaultRelayCertificate(), "the build");
  }
  return pins;
}

pbr::NodeHeartbeatDeps MakeHeartbeatDeps(pbr::NodeBootstrapResult& boot,
                                         std::shared_ptr<pbr::IRelayAudience> audience) {
  pbr::NodeHeartbeatDeps deps;
  deps.base_url = boot.config.registration.base_url;
  pbr::IdentityStore* identity = boot.identity.get();
  pbr::NodeBootstrapResult* node = &boot;
  deps.identity = [identity]() {
    pbr::HeartbeatIdentity out;
    if (auto loaded = identity->Get(); loaded && loaded->registered) {
      out.account_id = loaded->account_id;
      out.peer_id = loaded->peer_id;
    }
    return out;
  };
  deps.sign = [identity, audience](const std::string& account_id, const std::string& peer_id, const std::string& state,
                                   int64_t timestamp) -> pbr::Roe<pbr::HeartbeatSignature> {
    auto signed_heartbeat = pbr::SignRelayCommand(
        audience.get(), [identity](const std::vector<uint8_t>& bytes) { return identity->SignBytes(bytes); }, timestamp,
        [&](const std::string& peer, const pp::ExtArea& ext) {
          return pbr::BuildRelayHeartbeatSignBytes(peer, account_id, peer_id, state, timestamp, ext);
        });
    if (!signed_heartbeat) {
      return signed_heartbeat.error();
    }
    pbr::Object ext;
    pbr::WriteExtB64(ext, signed_heartbeat->ext);
    return pbr::HeartbeatSignature{.sign_version = signed_heartbeat->sign_version,
                                   .audience = signed_heartbeat->audience,
                                   .ext_b64 = ext.getString(pbr::kExtB64Key).value_or(""),
                                   .signature = signed_heartbeat->signature};
  };
  deps.refused = [audience](const std::string& code) { audience->Refused(code); };
  deps.post = [](const std::string& url, const std::string& body, const std::map<std::string, std::string>& headers,
                 long timeout_s) {
    return pbr::HttpClient::Post(url, body, headers, 64 * 1024,
                                 pbr::HttpTimeout{.total_s = timeout_s, .connect_s = std::min(timeout_s, 5L)});
  };
  deps.reregister = [node, audience]() {
    return pbr::PublishOrRenewMeshNodeListing(node->config, *node->identity, "", audience);
  };
  deps.unix_ms = []() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
  };
  deps.steady_ms = []() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  };
  return deps;
}

constexpr std::chrono::steady_clock::duration kPublishRetryInitial = std::chrono::seconds(10);
constexpr std::chrono::steady_clock::duration kPublishRetryMax = std::chrono::minutes(5);
/** After a refusal asking again will not change (T17): the registration is tried again once a day. */
constexpr std::chrono::steady_clock::duration kPublishRetryRefused = std::chrono::hours(24);

/**
 * The wait before the next registration try after `error`: once a day after a permanent refusal (426, a relay older
 * than this node, another identity; T17), else 10 s doubling to 5 min (`first`: the delay itself, not yet doubled).
 */
std::chrono::steady_clock::duration NextPublishRetryDelay(const std::chrono::steady_clock::duration delay,
                                                          const pbr::Error& error, const bool first) {
  if (pbr::IsPermanentRelayRefusal(error)) {
    return kPublishRetryRefused;
  }
  if (delay >= kPublishRetryRefused) {
    return kPublishRetryInitial; // the refusal is over: back to the ordinary backoff
  }
  return first ? delay : std::min<std::chrono::steady_clock::duration>(delay * 2, kPublishRetryMax);
}

/** A failed registration, logged unless the pins told the operator already (426: NodeUpgradeNotice). */
void NotePublishFailure(pbr::logging::Logger& log, const char* what, const pbr::Error& error) {
  if (!pbr::IsClientUpgradeRequired(error)) {
    log.warning << what << error.message;
  }
}

/**
 * The relay's client-compat, read for its node floor (A2); none without a registration URL. Its certificate
 * (`relay_certificate_b64`) is offered to the pins for the relay id the node names (SIGNED_FORMATS § 3.4: a channel
 * the highest is kept from).
 */
pbr::NodeCompatFloor MakeNodeCompatFloor(const pbr::NodeBootstrapResult& boot, std::shared_ptr<pbr::RelayPins> pins) {
  pbr::NodeCompatFloor::Fetch fetch;
  if (const std::string& relay = boot.config.registration.base_url; !relay.empty()) {
    auto client = std::make_shared<pbr::HttpClientCompatClient>(relay);
    const auto relay_id = pbr::RelayId::Parse(boot.config.registration.relay_id);
    fetch = [client, pins = std::move(pins), relay_id]() {
      auto document = client->Fetch();
      if (document && pins && relay_id && !document->relay_certificate_b64.empty()) {
        (void)pins->OfferCertificate(*relay_id, document->relay_certificate_b64, "client-compat");
      }
      return document;
    };
  }
  return pbr::NodeCompatFloor(std::move(fetch), pbr::AppVersionString(), []() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  });
}

pbr::StatusHttpSnapshot MakeSnapshot(pbr::NodeBootstrapResult& boot) {
  pbr::StatusHttpSnapshot snap;
  snap.edition = kEdition;
  snap.services = g_services;
  snap.dormant = g_dormant;
  snap.host_running = boot.mesh && boot.mesh->IsRunning();
  if (boot.mesh) {
    // Prefer ranked advertised front (global /ip6 or LAN) over raw wildcard bind.
    snap.listen_multiaddrs = boot.mesh->AdvertisedListenMultiaddrs();
    if (!snap.listen_multiaddrs.empty()) {
      snap.listen_multiaddr = snap.listen_multiaddrs.front();
    } else {
      snap.listen_multiaddr = boot.mesh->AmpListenMultiaddr();
    }
    if (boot.mesh->Amp()) {
      snap.peer_id = boot.mesh->Amp()->LocalPeerId();
    }
    snap.circuit_relay = boot.mesh->AmpCircuitServer() && boot.mesh->AmpCircuitServer()->IsStarted() &&
                         boot.mesh->AmpCircuitServer()->ServeInbound();
    snap.media_relay = boot.mesh->AmpMediaRelayServer() && boot.mesh->AmpMediaRelayServer()->IsStarted() &&
                       boot.mesh->AmpMediaRelayServer()->ServeInbound();
    snap.dht = boot.mesh->AmpDht() && boot.mesh->AmpDht()->IsStarted();
    snap.reachability_json = boot.mesh->Reachability().FormatOpsStatusJson();
    if (boot.mesh->AmpDht()) {
      snap.dht_json = boot.mesh->AmpDht()->FormatOpsStatusJson();
    }
  }
  return snap;
}

/**
 * `pp-node operator …` (projects/node-relay NR012): certify this relay from the shell. The node's own options
 * (`--config`, `--profile`, `--pin`) open its profile as for a start, with the node stopped (the data folder's lock
 * says so otherwise); the rest go to the command. Only a build with the relay role has it.
 */
int RunOperator(int argc, char** argv) {
  std::vector<std::string> args;
  std::string pin;
  std::string profile_override = EnvOrEmpty("PP_NODE_PROFILE");
  for (int i = 2; i < argc; ++i) {
    if (std::strcmp(argv[i], "--pin") == 0 && i + 1 < argc) {
      pin = argv[++i];
    } else if (std::strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
      profile_override = argv[++i];
    } else if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
      ++i; // LoadNodeConfig reads --config from argv
    } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
#if defined(PP_NODE_HAS_RELAY)
      std::cout << pbr::relay::OperatorUsage();
#endif
      return 0;
    } else {
      args.emplace_back(argv[i]);
    }
  }
#if defined(PP_NODE_HAS_RELAY)
  if (args.empty()) {
    std::cerr << pbr::relay::OperatorUsage();
    return 2;
  }
  pbr::NodeBootstrapOptions options;
  options.argc = argc;
  options.argv = argv;
  options.pin = pin;
  options.profile_override = profile_override;
  auto opened = pbr::OpenPpNodeProfile(options);
  if (!opened) {
    std::cerr << "pp-node operator: " << opened.error().message << "\n";
    return 1;
  }
  pbr::relay::OperatorNode node;
  const auto public_key = opened->identity->GetDeviceMlDsaPublicKey();
  auto typed = public_key ? pbr::TypedSigningPublicKey(*public_key) : pbr::Roe<pbr::ByteVector>(pbr::Error("no key"));
  auto peer_id = public_key ? pp::PeerIdFromMlDsaPublicKey(*public_key) : pbr::Roe<std::string>(pbr::Error("no key"));
  if (!typed || !peer_id) {
    std::cerr << "pp-node operator: this node has no identity key yet\n";
    return 1;
  }
  node.transport_typed = std::move(*typed);
  node.peer_id = std::move(*peer_id);
  node.relay_dir = opened->profile_data_dir + "/relay";
  node.data_dir = opened->data_dir;
  node.clock = [] { return pbr::util::NowUnixMs(); };
  node.advertise_addrs = opened->config.mesh.advertise_multiaddrs;
  return pbr::relay::RunOperatorCommand(args, node, std::cout, std::cerr);
#else
  (void)args;
  std::cerr << "pp-node operator: this build has no relay role (pp-node-plus has it)\n";
  return 2;
#endif
}

} // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::strcmp(argv[1], "operator") == 0) {
    return RunOperator(argc, argv);
  }
  bool debug_mode = false;
  std::string pin;
  // Env defaults; CLI overwrites below (CLI → env → file).
  std::string profile_override = EnvOrEmpty("PP_NODE_PROFILE");
  bool print_status = false;
  std::string status_addr_spec =
      std::string(pbr::kDefaultStatusHttpBindHost) + ":" + std::to_string(pbr::kDefaultStatusHttpBindPort);
  if (const char* env_addr = std::getenv("PP_NODE_STATUS_ADDR")) {
    status_addr_spec = env_addr;
  }
  std::string status_token = EnvOrEmpty("PP_NODE_STATUS_TOKEN");
  std::string log_level = EnvOrEmpty("PP_NODE_LOG_LEVEL");
  std::string ledger_role = EnvOrEmpty("PP_NODE_LEDGER_ROLE");
  std::string ledger_dir = EnvOrEmpty("PP_NODE_LEDGER_DIR");

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
      PrintUsage(argv[0]);
      return 0;
    }
    if (std::strcmp(argv[i], "--debug") == 0) {
      debug_mode = true;
    } else if (std::strcmp(argv[i], "--status") == 0) {
      print_status = true;
    } else if (std::strcmp(argv[i], "--status-addr") == 0 && i + 1 < argc) {
      status_addr_spec = argv[++i];
    } else if (std::strcmp(argv[i], "--status-token") == 0 && i + 1 < argc) {
      status_token = argv[++i];
    } else if (std::strcmp(argv[i], "--pin") == 0 && i + 1 < argc) {
      pin = argv[++i];
    } else if (std::strcmp(argv[i], "--log-level") == 0 && i + 1 < argc) {
      log_level = argv[++i];
    } else if (std::strcmp(argv[i], "--ledger-role") == 0 && i + 1 < argc) {
      ledger_role = argv[++i];
    } else if (std::strcmp(argv[i], "--ledger-dir") == 0 && i + 1 < argc) {
      ledger_dir = argv[++i];
    } else if (std::strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
      profile_override = argv[++i];
    } else if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
      ++i; // LoadNodeConfig reads --config from argv
    } else {
      std::cerr << "Unknown argument: " << argv[i] << "\n";
      PrintUsage(argv[0]);
      return 2;
    }
  }

  const auto level = NodeLogLevel(log_level, debug_mode);
  if (!level) {
    std::cerr << "--log-level must be debug, info, warning or error\n";
    return 2;
  }
  LedgerRoleSlot ledger;
  if (auto configured = ledger.Configure(ledger_role, ledger_dir); !configured) {
    std::cerr << configured.error().message << "\n";
    return 2;
  }

  auto root = pbr::logging::getRootLogger();
  root.setLevel(*level);
  pbr::logging::setEmitFloor(pbr::DefaultEmitFloor(debug_mode));

  std::signal(SIGINT, OnSignal);
  std::signal(SIGTERM, OnSignal);

  // Which build this is, so a node's log names it (release-compatibility "A build says what it is"). Local only:
  // the relay still gets node_version alone (frozen wire).
  g_services = SplitNames(PP_NODE_SERVICE_NAMES);
  root.info << "pp-node.build edition=" << kEdition << " services=" << JoinNames(g_services)
            << " version=" << pbr::AppVersionString() << " commit=" << pbr::BuildCommit()
            << " tag=" << (*pbr::BuildTag() != '\0' ? pbr::BuildTag() : "-");

  pbr::NodeBootstrapOptions options;
  options.argc = argc;
  options.argv = argv;
  options.pin = pin;
  options.profile_override = profile_override;

  auto boot = pbr::BootstrapPpNode(options);
  if (!boot) {
    root.error << "pp-node bootstrap failed: " << boot.error().message;
    return 1;
  }

  // A service this build lacks keeps its data and is not served; another build serves it again (NR001).
  // NR001's rule 4: asking for a service this build lacks fails the start; a section without an ask is ignored.
  const std::vector<std::string> known_services = SplitNames(PP_NODE_KNOWN_SERVICE_NAMES);
  pbr::ApplyPpNodeServiceEnvOverlays(boot->config, known_services);
  auto asks = pbr::CheckPpNodeServiceAsks(boot->config, g_services, known_services);
  if (!asks) {
    root.error << asks.error().message;
    ShutdownNode(*boot);
    return 2;
  }
  for (const std::string& service : *asks) {
    root.info << "node." << service << " settings ignored: this build has no " << service;
  }
  g_dormant = DormantServices(boot->profile_data_dir);
  if (!g_dormant.empty()) {
    root.warning << "data for services this build lacks is kept, not served: " << JoinNames(g_dormant)
                 << " (a build with them serves it again)";
  }

  if (print_status) {
    boot->mesh->RunReachabilityProbeBlocking(/*try_upnp_first=*/false);
    auto snap = MakeSnapshot(*boot);
    auto root_obj = pbr::TryParseObject(snap.reachability_json);
    pbr::Object out = root_obj ? std::move(*root_obj) : pbr::Object{};
    out.set("host_running", snap.host_running);
    out.set("dht", snap.dht);
    if (!snap.dht_json.empty()) {
      if (auto dht = pbr::TryParseObject(snap.dht_json)) {
        out.set("dht_stats", *dht);
      }
    }
    std::cout << pbr::DumpJson(out) << std::endl;
    ShutdownNode(*boot);
    return 0;
  }

  const std::shared_ptr<pbr::RelayPins> relay_pins = OpenNodeRelayPins(*boot);
  const std::shared_ptr<pbr::IRelayAudience> relay_audience =
      relay_pins->AudienceFor(boot->config.registration.base_url);
  // Operator metrics for /metrics (node-monitoring); goes before the mesh stops.
  pbr::ScopedMetricsCollector node_metrics = pbr::RegisterNodeMetrics(*boot);
  // Heartbeat runs only where the operator turned it on and this node publishes itself to a mesh directory
  // (opt-in: it tells the directory when the node is up and from where — privacy P011).
  std::optional<pbr::NodeHeartbeat> heartbeat;
  if (boot->config.mesh.mesh_publish && boot->config.mesh.mesh_heartbeat &&
      !boot->config.registration.base_url.empty()) {
    heartbeat.emplace(MakeHeartbeatDeps(*boot, relay_audience));
  }
  pbr::StatusHttpServer status_http;
  if (auto bind = pbr::ParseStatusHttpBind(status_addr_spec)) {
    pbr::StatusHttpAuthConfig auth;
    auth.bearer_token = status_token;
    if (status_token.empty() && !pbr::IsLoopbackStatusBindHost(bind->host)) {
      // PB-027: anyone who reaches the port reads /status and /metrics. A firewall may be all that
      // stands in front of it; set PP_NODE_STATUS_TOKEN (a refusal here is planned once deploys do).
      root.warning << "status HTTP on " << bind->host << " without a token: set PP_NODE_STATUS_TOKEN";
    }
    pbr::NodeBootstrapResult* boot_ptr = &(*boot);
    // Lab only (pp_local_test.sh --suite dht): GET /dht/find?peer_id=… starts a DHT lookup.
    pbr::StatusHttpActions actions;
    if (const char* lab_find = std::getenv("PP_NODE_LAB_DHT_FIND"); lab_find && std::string(lab_find) == "1") {
      actions.dht_find = [boot_ptr](const std::string& peer_id) {
        auto* dht = boot_ptr->mesh ? boot_ptr->mesh->AmpDht() : nullptr;
        if (!dht || !dht->IsStarted()) {
          return false;
        }
        dht->FindPeer(peer_id, [peer_id](pbr::mesh::AmpDhtProtocol::FindPeerRoe found) {
          auto log = pbr::logging::getLogger("pp-node");
          if (found) {
            log.info << "lab dht find " << peer_id << " found from_cache=" << found->from_cache;
          } else {
            log.info << "lab dht find " << peer_id << " failed: " << found.error().message;
          }
        });
        return true;
      };
    }
    // State control steers the node: loopback binds only. Draining (or retiring) makes every service take nothing new
    // and say so in its replies (p2p-mesh N033), heartbeat or not; with one, the directory hears it too.
    if (pbr::IsLoopbackStatusBindHost(bind->host)) {
      pbr::NodeHeartbeat* hb = heartbeat ? &*heartbeat : nullptr;
      actions.set_state = [hb, boot_ptr](const std::string& state) {
        const auto parsed = pbr::ParseHeartbeatState(state);
        if (!parsed || (hb && !hb->SetState(*parsed))) {
          return false;
        }
        if (boot_ptr->mesh) {
          boot_ptr->mesh->OwnLoad().SetDraining(state != "active");
        }
        return true;
      };
    }
    if (auto started = status_http.Start(
            *bind, std::move(auth), [boot_ptr]() { return MakeSnapshot(*boot_ptr); }, std::move(actions));
        !started) {
      root.error << "status HTTP failed: " << started.error().message;
      ShutdownNode(*boot);
      return 1;
    }
  } else if (!status_addr_spec.empty()) {
    root.error << "invalid --status-addr (use host:port, or empty to disable)";
    ShutdownNode(*boot);
    return 2;
  }

  // The protocols the node's services serve, combined: the ledger role's and the relay's (node-services SV007).
  pbr::NodeAppProtocols app_protocols(
      [mesh = boot->mesh.get()](std::vector<std::string> protocols) { mesh->SetAppProtocols(std::move(protocols)); });
  if (auto started = ledger.Start(*boot, app_protocols); !started) {
    root.error << "ledger role failed to start: " << started.error().message;
    status_http.Stop();
    node_metrics.Reset();
    ShutdownNode(*boot);
    return 1;
  }

  NodeServicesSlot node_services;
  if (auto started = node_services.Start(*boot, app_protocols); !started) {
    root.error << "node service failed to start: " << started.error().message;
    ledger.Stop();
    status_http.Stop();
    node_metrics.Reset();
    ShutdownNode(*boot);
    return 1;
  }

  auto schedule_probe = [&]() { boot->mesh->StartReachabilityProbe(/*try_upnp_first=*/false); };
  schedule_probe();

  // The relay's node floor (A2): below it, no registration and no heartbeat there (one ERROR); the mesh runs on.
  pbr::NodeCompatFloor node_floor = MakeNodeCompatFloor(*boot, relay_pins);
  bool relay_calls_allowed = node_floor.RelayCallsAllowed();

  // Publish/renew mesh_node listing when advertise multiaddrs configured (N027); a failed first
  // publish is retried with backoff below until the node is registered.
  std::chrono::steady_clock::duration publish_retry_delay = kPublishRetryInitial;
  auto publish_retry_due = std::chrono::steady_clock::now();
  bool publish_pending = !relay_calls_allowed;
  if (relay_calls_allowed) {
    if (auto published = pbr::PublishOrRenewMeshNodeListing(boot->config, *boot->identity, "", relay_audience);
        !published) {
      NotePublishFailure(root, "mesh directory publish skipped/failed: ", published.error());
      publish_pending = true;
      publish_retry_delay = NextPublishRetryDelay(publish_retry_delay, published.error(), true);
      publish_retry_due += publish_retry_delay;
    }
  }

  root.info << "pp-node running (SIGINT/SIGTERM to stop)";
  auto last_probe = std::chrono::steady_clock::now();
  auto last_mesh_publish = std::chrono::steady_clock::now();
  // MeshPump drives the mesh (the only driver); this loop only schedules node chores.
  int exit_code = 0;
  while (!g_stop.load()) {
    if (const auto failed = ledger.Failure()) {
      root.error << "ledger role ended: " << *failed;
      exit_code = 1;
      break;
    }
    if (const auto failed = node_services.Failure()) {
      root.error << "node service ended: " << *failed;
      exit_code = 1;
      break;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last_probe > std::chrono::seconds(60)) {
      last_probe = now;
      schedule_probe();
    }
    if (const bool allowed = node_floor.RelayCallsAllowed(); allowed != relay_calls_allowed) {
      relay_calls_allowed = allowed;
      if (allowed) { // the floor no longer excludes this node: register there again now
        publish_pending = true;
        publish_retry_delay = kPublishRetryInitial;
        publish_retry_due = now;
      }
    }
    if (relay_calls_allowed && publish_pending && now >= publish_retry_due) {
      if (auto published = pbr::PublishOrRenewMeshNodeListing(boot->config, *boot->identity, "", relay_audience);
          published) {
        publish_pending = false;
        last_mesh_publish = now;
      } else {
        NotePublishFailure(root, "mesh directory publish retry failed: ", published.error());
        publish_retry_delay = NextPublishRetryDelay(publish_retry_delay, published.error(), false);
        publish_retry_due = now + publish_retry_delay;
      }
    }
    if (heartbeat && relay_calls_allowed) {
      heartbeat->Tick();
    }
    if (relay_calls_allowed && !publish_pending && now - last_mesh_publish > std::chrono::hours(12)) {
      last_mesh_publish = now;
      if (auto published = pbr::PublishOrRenewMeshNodeListing(boot->config, *boot->identity, "", relay_audience);
          !published) {
        NotePublishFailure(root, "mesh directory renew failed: ", published.error());
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }

  root.info << "pp-node shutting down";
  if (heartbeat && relay_calls_allowed) {
    heartbeat->SendFinal(); // before the mesh stops; bounded by a short timeout
  }
  node_services.Stop(); // before the mesh stops, like the ledger role
  ledger.Stop();        // its protocols withdrawn, its thread joined — before the mesh stops
  status_http.Stop();
  node_metrics.Reset();
  ShutdownNode(*boot);
  return exit_code;
}
