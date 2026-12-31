#include "core/base/ProductIdentity.h"
#include "app/NodeBootstrap.h"
#include "app/NodeChild.h"
#include "app/NodeEnvOverlay.h"
#include "app/NodeHeartbeat.h"
#include "app/NodeMetrics.h"
#include "app/NodeServiceAsks.h"
#include "app/NodeMeshPublish.h"
#include "app/NodeParties.h"
#include "app/NodeReach.h"
#include "app/NodeUpgradeNotice.h"
#include "app/NodeStatus.h"
#include "app/NodeHomePage.h"
#include "app/NodeKeptPin.h"
#include "app/NodeOwnerStatus.h"
#include "app/NodeThirdPartyNotices.h"

#include "core/base/EnvRead.h"
#include "core/crypto/ProfileSecretsEngine.h"
#include "core/product/status/StatusHttpServer.h"
#include "core/crypto/SignedBytes.h"
#include "core/crypto/TypedBlob.h"
#include "core/net/RelayTransport.h"
#include "core/product/PlatformLogDefaults.h"
#include "core/product/DeploymentProfile.h"
#include "common/runtime/AppRuntime.h"
#include "common/LogText.h"
#include "common/Logger.h"
#include "common/Utilities.h"
#include "common/ValueJson.h"
#include "crypto/PeerId.h"
#include "mesh/dht/AmpDhtProtocol.h"
#include "mesh/host/MeshHost.h"
#include "core/net/HttpClient.h"
#include "core/net/OrgBackendClientsImpl.h"
#include "core/net/RegistrationSignPayload.h"
#include "core/product/AppVersion.h"
#include "core/product/BuildInfo.h"
#include "core/product/DevTools.h"
#include "core/net/certificate/RelayOrigins.h"
#include "core/net/RelayPins.h"
#include "mesh/reachability/Reachability.h"
#if defined(PP_NODE_HAS_LEDGER)
#include "node/ledger/LedgerRole.h"
#endif
#if defined(PP_NODE_HAS_RELAY)
#include "node/relay/RelayOperatorCommand.h"
#include "node/relay/RelayService.h"
#include "node/relay/RelaySettings.h"
#endif
#if defined(PP_NODE_HAS_MAILBOX)
#include "node/mailbox/MailboxService.h"
#include "node/mailbox/MailboxSettings.h"
#endif
#if defined(PP_NODE_HAS_STORE)
#include "node/store/StoreOperatorCommand.h"
#include "node/store/StoreService.h"
#include "node/store/StoreSettings.h"
#endif
#if defined(PP_NODE_HAS_RELAY) && defined(PP_NODE_HAS_LEDGER)
#include "app/NodePaymentLedgers.h"
#endif

#include <atomic>
#include <chrono>
#include <functional>
#include <csignal>
#include <mutex>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <algorithm>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#include "node/Names.h"

namespace {

std::atomic<bool> g_stop{false};
// `--child` (docs/CHILD.md): its standard output, and whether the stop came from its standard input's end.
std::unique_ptr<pp::node::ChildOutput> g_child_output;
std::atomic<bool> g_parent_gone{false};

/** With `--child`, the line that says why the node does not start, written before it exits; nothing otherwise. */
void RefuseToParent(const pp::node::NodeStartRefusal refusal, const std::string& message) {
  if (g_child_output) {
    g_child_output->Put(pp::node::ChildRefusalLine(refusal, message));
    g_child_output->Drain(std::chrono::seconds(2));
  }
}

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
            << "Headless mesh node. Always Node.\n"
            << "Certify its relay (pp-node-plus): " << argv0 << " operator --help\n"
            << "This build: " << kEdition << ", services: " << JoinNames(SplitNames(PP_NODE_SERVICE_NAMES))
            << " (projects/node-relay NR001)\n"
            << "Precedence: CLI flags → environment → config file → defaults.\n"
            << "\n"
            << "Options:\n"
            << "  --config <path>       Config JSON (or PP_CONFIG). None: defaults + environment\n"
            << "                        (never the desktop app's config of the same user)\n"
            << "  --status              Print reachability JSON and exit (nr ops)\n"
            << "  --status-addr <addr>  HTTP admin bind (default 127.0.0.1:18518).\n"
            << "                       Use 0.0.0.0:18518 (or a host IP) for console/probes.\n"
            << "                       Empty string disables. Env: PP_NODE_STATUS_ADDR\n"
            << "  --status-token <tok>  Optional Bearer token for /healthz, /status and /metrics.\n"
            << "                       Env: PP_NODE_STATUS_TOKEN\n"
            << "  --pin <pin>           Profile PIN (or PP_PIN, or the kept PIN file) — required\n"
            << "  --first-run           Without a PIN, ask for it on the home page (the status server)\n"
            << "                        and keep it (or PP_NODE_FIRST_RUN=1; projects/home-node)\n"
            << "  --ledger-role <role>  Run a pp-ledger relay or miner on this node's mesh (relay|miner;\n"
            << "                        or PP_NODE_LEDGER_ROLE)\n"
            << "  --ledger-dir <path>   Its work directory: config.json, keys, data (or PP_NODE_LEDGER_DIR;\n"
            << "                        default <profile data dir>/ledger)\n"
            << "  --profile <label>     Profile label (or PP_NODE_PROFILE)\n"
            << "  --log-level <level>   debug|info|warning|error (or PP_NODE_LOG_LEVEL; default info)\n"
            << "  --debug               Verbose logging (--log-level debug)\n"
            << "  --child               Run as a parent process's child (docs/CHILD.md): stop when standard\n"
            << "                        input ends; standard output carries JSON lines only (the claim code)\n"
            << "  --third-party-notices Print the notices of the third-party code in this build and exit\n"
            << "                        (also THIRD_PARTY_NOTICES.md in its package)\n"
            << "  --help                Show this help\n"
            << "\n"
            << "Deploy env (see docs/CONFIGURATION.md):\n"
            << "  PP_NODE_DATA_DIR, PP_NODE_AMP_UDP_PORT, PP_NODE_BOOTSTRAP_PEERS,\n"
            << "  PP_NODE_CAP_CIRCUIT_RELAY, PP_NODE_CAP_MEDIA_RELAY, PP_NODE_CAP_DHT, PP_NODE_DHT_K,\n"
            << "  PP_NODE_CAPACITY_RESERVATIONS, PP_NODE_CAPACITY_BRIDGES, PP_NODE_CAPACITY_GROUP_CALLS,\n"
            << "  PP_NODE_LIMITS_MAX_LINKS, PP_NODE_LIMITS_MAX_PENDING_INBOUND, PP_NODE_LIMITS_PER_SOURCE,\n"
            << "  PP_NODE_LIMITS_MAX_SOURCES, PP_NODE_LIMITS_PER_ASSOCIATION, PP_NODE_LIMITS_OPENS,\n"
            << "  PP_NODE_LIMITS_MIN_REKEY_INTERVAL_MS, PP_NODE_LIMITS_TURN_BUDGET_US,\n"
            << "  PP_NODE_LIMITS_UNANSWERED_SEND_WINDOW_MS\n"
            << "  (PP_NODE_CAPACITY_LINKS: deprecated, read as PP_NODE_LIMITS_MAX_LINKS),\n"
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
std::optional<pp::node::logging::Level> NodeLogLevel(const std::string& name, const bool debug_mode) {
  if (debug_mode || name == "debug") {
    return pp::node::logging::kLevelDebug;
  }
  if (name.empty() || name == "info") {
    return pp::node::logging::Level::INFO;
  }
  if (name == "warning") {
    return pp::node::logging::Level::WARNING;
  }
  if (name == "error") {
    return pp::node::logging::Level::ERROR;
  }
  return std::nullopt;
}

/**
 * The node's pp-ledger role, if asked for (--ledger-role): it runs on the node's mesh runtime and stops
 * before the mesh. Without the ledger in this build (PP_WITH_LEDGER=OFF) asking for one fails.
 */
class LedgerRoleSlot {
public:
  /** Checks the flags before bootstrap; an error is a usage error. */
  pp::node::Roe<void> Configure(const std::string& role, std::string dir) {
    if (role.empty()) {
      return {};
    }
#if defined(PP_NODE_HAS_LEDGER)
    role_ = pp::node::ledger::LedgerRole::RoleNamed(role);
    if (!role_) {
      return pp::node::Error("--ledger-role must be relay or miner (a beacon runs standalone only)");
    }
    dir_ = std::move(dir);
    return {};
#else
    (void)dir;
    return pp::node::Error("this pp-node is built without the ledger role (PP_WITH_LEDGER=OFF)");
#endif
  }

  pp::node::Roe<void> Start(pp::node::NodeBootstrapResult& boot) {
#if defined(PP_NODE_HAS_LEDGER)
    if (!role_) {
      return {};
    }
    pp::node::ledger::LedgerRole::Options options;
    options.role = *role_;
    options.work_dir = dir_.empty() ? boot.profile_data_dir + "/ledger" : dir_;
    return ledger_.Start(*boot.mesh, std::move(options));
#else
    (void)boot;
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
  std::optional<pp::node::ledger::LedgerRole::Role> role_;
  std::string dir_;
  pp::node::ledger::LedgerRole ledger_;
#endif
};

/**
 * The node services this build links (projects/node-relay NR001), but the ledger role (its slot above): each runs on
 * the node's mesh runtime and stops before the mesh. One member per service, under its own PP_NODE_HAS_<SERVICE>, which
 * its library defines: a binary built with the service starts it (cmake/PpNodeServices.cmake). Each has its own
 * settings (`node.<service>.…`). The relay role starts first, and the services it serves (the mailbox, the store) after
 * it.
 */
class NodeServicesSlot {
public:
  /** The answer to the owner's `owner-status` call, which the relay serves from Start on; set before Start. */
  void SetOwnerStatus(std::function<pp::node::Object()> answer) { owner_status_ = std::move(answer); }

  pp::node::Roe<void> Start(pp::node::NodeBootstrapResult& boot) {
    std::string started;
    auto log = pp::node::logging::getRootLogger();
#if defined(PP_NODE_HAS_RELAY)
    std::vector<std::string> unknown;
    auto settings = pp::node::relay::RelaySettings::Read(
        boot.config.node.getObject("relay"), [](const char* name) -> const char* { return std::getenv(name); },
        &unknown);
    if (!settings) {
      return settings.error();
    }
    for (const std::string& key : unknown) {
      log.warning << "node.relay." << key << " is not a relay setting; ignored";
    }
    log.info << "relay: " << settings->Describe();
    pp::node::relay::RelayService::Options relay_options;
    relay_options.work_dir = boot.profile_data_dir + "/relay";
    relay_options.settings = *settings;
    // Its own key, typed: a relay with no certificate can be claimed by its owner's app (CLAIM.md; home-node HN005).
    if (const auto key = boot.identity->GetDeviceMlDsaPublicKey()) {
      if (auto typed = pp::node::TypedSigningPublicKey(*key)) {
        relay_options.transport_typed = std::move(*typed);
      }
    }
#if defined(PP_NODE_HAS_LEDGER)
    // Payment (projects/relay-payment RP003): the ledger networks the relay can read, from its settings and cards.
    if (settings->enabled) {
      const std::string folder = pp::node::app::PaymentNetworksFolder(*settings, boot.profile_data_dir);
      payment_ledgers_ =
          std::make_shared<pp::node::app::NodePaymentLedgers>(*boot.mesh, *settings, folder, relay_options.work_dir);
      relay_options.payment_networks = [ledgers = payment_ledgers_]() { return ledgers->Networks(); };
      relay_options.payment_ledger = [ledgers = payment_ledgers_](const std::string& network) {
        return ledgers->Ledger(network);
      };
    }
#endif
    if (auto ok = relay_.Start(*boot.mesh, std::move(relay_options)); !ok) {
      return ok;
    }
    if (relay_.Started()) {
      started += " relay";
      if (const pp::node::RelayCertificate* certificate = relay_.Certificate()) {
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
        log.warning << "relay: no certificate, so clients cannot pin it yet: claim it from the app with the code on "
                       "the home page (first-run mode), or see pp-node operator --help";
      }
    }
#endif
#if defined(PP_NODE_HAS_MAILBOX)
    std::vector<std::string> mailbox_unknown;
    auto mailbox_settings = pp::node::mailbox::MailboxSettings::Read(
        boot.config.node.getObject("mailbox"), [](const char* name) -> const char* { return std::getenv(name); },
        &mailbox_unknown);
    if (!mailbox_settings) {
      return mailbox_settings.error();
    }
    for (const std::string& key : mailbox_unknown) {
      log.warning << "node.mailbox." << key << " is not a mailbox setting; ignored";
    }
    log.info << "mailbox: " << mailbox_settings->Describe() << (relay_.Started() ? "" : ", runs only on a relay");
    pp::node::mailbox::MailboxService::Options mailbox_options;
    mailbox_options.work_dir = boot.profile_data_dir + "/mailbox";
    mailbox_options.settings = *mailbox_settings;
    if (auto ok = mailbox_.Start(relay_, std::move(mailbox_options)); !ok) {
      return ok;
    }
    if (mailbox_.Started()) {
      started += " mailbox";
    }
#endif
#if defined(PP_NODE_HAS_STORE)
    std::vector<std::string> store_unknown;
    auto store_settings = pp::node::store::StoreSettings::Read(
        boot.config.node.getObject("store"), [](const char* name) -> const char* { return std::getenv(name); },
        &store_unknown);
    if (!store_settings) {
      return store_settings.error();
    }
    for (const std::string& key : store_unknown) {
      log.warning << "node.store." << key << " is not a store setting; ignored";
    }
    log.info << "store: " << store_settings->Describe() << (relay_.Started() ? "" : ", runs only on a relay");
    pp::node::store::StoreService::Options store_options;
    store_options.work_dir = boot.profile_data_dir + "/store";
    store_options.settings = *store_settings;
    store_on_ = store_settings->enabled;
    if (auto ok = store_.Start(relay_, *boot.mesh, std::move(store_options)); !ok) {
      return ok;
    }
    if (store_.Started()) {
      started += " store";
    }
#endif
#if defined(PP_NODE_HAS_RELAY)
    // The owner reads the node's status over Amp (pp-specs OWNER_STATUS.md § `owner-status`).
    if (relay_.Started() && owner_status_) {
      relay_.AddOwnerCall(std::string(pp::core::relay_op::kOwnerStatus),
                          [status = owner_status_](const pp::node::Object&) {
                            pp::node::relay::RelayAnswer answer;
                            answer.body = status();
                            return answer;
                          });
    }
    // Every service has added its calls: the relay serves them now, and advertises its protocol.
    if (auto served = relay_.Serve(); !served) {
      return served;
    }
#endif
    (void)boot;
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

  /**
   * A claim took (CLAIM.md; its certificate is installed): the services start again, so the relay serves as the claimed
   * relay (its owner, its registrations) and the mailbox with it. True when it did.
   */
  pp::node::Roe<bool> RestartIfClaimed(pp::node::NodeBootstrapResult& boot) {
#if defined(PP_NODE_HAS_RELAY)
    if (relay_.TakeClaimed()) {
      Stop();
      if (auto started = Start(boot); !started) {
        return started.error();
      }
      return true;
    }
#endif
    (void)boot;
    return false;
  }

  /** The claim code in both forms while the relay can be claimed (CLAIM.md); none otherwise, or in a build without it. */
  std::optional<pp::node::NodeHomePage::ClaimCodes> ClaimCodes() {
#if defined(PP_NODE_HAS_RELAY)
    auto text = relay_.ClaimCode(pp::core::RelayLinkForm::kText);
    if (!text) {
      return std::nullopt;
    }
    return pp::node::NodeHomePage::ClaimCodes{*text, relay_.ClaimCode(pp::core::RelayLinkForm::kQr).value_or("")};
#else
    return std::nullopt;
#endif
  }

  /** The claim code's text form and when its secret ends, for `--child`'s line; as ClaimCodes, none otherwise. */
  std::optional<pp::node::ChildClaimCode> ChildClaimCode() {
#if defined(PP_NODE_HAS_RELAY)
    auto text = relay_.ClaimCode(pp::core::RelayLinkForm::kText);
    if (!text) {
      return std::nullopt;
    }
    return pp::node::ChildClaimCode{std::move(*text), relay_.ClaimCodeEnds()};
#else
    return std::nullopt;
#endif
  }

  /**
   * The devices of the relay's owner and members whose registrations hold (RelayService::HeldDevicePeerIds): empty
   * without a relay; none when they could not be read.
   */
  std::optional<std::vector<std::string>> HeldDevicePeerIds() const {
#if defined(PP_NODE_HAS_RELAY)
    return relay_.HeldDevicePeerIds();
#else
    return std::vector<std::string>{};
#endif
  }

  /** The relay's owner (its certificate's), when it has one. */
  std::optional<std::string> Owner() const {
#if defined(PP_NODE_HAS_RELAY)
    return relay_.Owner();
#else
    return std::nullopt;
#endif
  }

  /** What the services tell the owner's status (home-node HN006): accounts, messages held, payment, the store. */
  void FillOwnerStatus(pp::node::NodeOwnerStatus& status) const {
#if defined(PP_NODE_HAS_RELAY)
    status.in_use.accounts = relay_.CountRegistrations();
    if (const auto payment = relay_.Payment()) {
      pp::node::NodeOwnerStatus::Payment shown;
      shown.price_minor = static_cast<int64_t>(payment->price_minor);
      shown.currency = payment->currency;
      shown.offer_network = payment->network;
      for (const auto& network : payment->networks) {
        shown.networks.push_back({network.id, network.available, network.reason});
      }
      status.payment = std::move(shown);
    }
#endif
#if defined(PP_NODE_HAS_MAILBOX)
    if (pp::node::mailbox::MailboxStore* store = mailbox_.Store()) {
      if (const auto totals = store->TotalsNow()) {
        status.in_use.messages_held = static_cast<int64_t>(totals->records);
      }
    }
#endif
#if defined(PP_NODE_HAS_STORE)
    if (const auto view = store_.Status()) {
      pp::node::NodeOwnerStatus::Store shown;
      shown.blobs = view->totals.blobs;
      shown.bytes = view->totals.bytes;
      shown.budget_bytes = view->budget_bytes;
      shown.full = view->full;
      shown.largest_account_bytes = view->totals.largest_account_bytes;
      shown.damaged_chunks = view->totals.damaged_chunks;
      shown.reports = view->totals.reports;
      shown.reached_through_public_node = view->reach == "punch_only";
      status.store = shown;
    } else if (relay_.Started() && !store_on_) {
      pp::node::NodeOwnerStatus::Store off;
      off.on = false;
      status.store = off;
    }
#endif
#if defined(PP_NODE_HAS_RELAY)
    status.ends_at = relay_.EndsAt();
#endif
    (void)status;
  }

  /** Before the mesh stops. */
  void Stop() {
#if defined(PP_NODE_HAS_STORE)
    store_.Stop();
#endif
#if defined(PP_NODE_HAS_MAILBOX)
    mailbox_.Stop();
#endif
#if defined(PP_NODE_HAS_RELAY) && defined(PP_NODE_HAS_LEDGER)
    // Before the relay: a ledger read under way stops at its next block and later ones fail at once, so the relay's
    // watcher ends its pass without running out its budgets. Its ledger reads use the mesh.
    if (payment_ledgers_) {
      payment_ledgers_->Close();
    }
#endif
#if defined(PP_NODE_HAS_RELAY)
    relay_.Stop();
#endif
  }

private:
  std::function<pp::node::Object()> owner_status_;
#if defined(PP_NODE_HAS_RELAY) && defined(PP_NODE_HAS_LEDGER)
  std::shared_ptr<pp::node::app::NodePaymentLedgers> payment_ledgers_;
#endif
#if defined(PP_NODE_HAS_RELAY)
  pp::node::relay::RelayService relay_;
#endif
#if defined(PP_NODE_HAS_MAILBOX)
  pp::node::mailbox::MailboxService mailbox_; // after relay_: destroyed before it
#endif
#if defined(PP_NODE_HAS_STORE)
  pp::node::store::StoreService store_; // after relay_: destroyed before it
  bool store_on_ = true;
#endif
};

void ShutdownNode(pp::node::NodeBootstrapResult& boot) {
  if (boot.connectivity) {
    boot.connectivity->InvalidateAsyncOps(); // its callbacks read the mesh
  }
  if (boot.mesh) {
    boot.mesh->Stop();
  }
  if (boot.connectivity) {
    boot.connectivity->ResetAfterMeshStop();
    boot.connectivity->Clear();
  }
  if (pp::node::AppRuntime::IsRunning()) {
    pp::node::AppRuntime::Shutdown();
  }
  pp::node::CloseNodeProfile(boot);
}

/**
 * The node's relay identity (pp-specs contracts/relay/CERTIFICATE_V2.md): the relay it registers at is expected to
 * prove `registration.relay_id` (PP_NODE_REGISTRATION_RELAY_ID; the compiled prod relay's with the compiled URL, whose
 * build certificate is the floor), kept in `relay_pins.json` in its data directory with the highest certificate seen
 * (`relay-identity`, the build): its transport key's PeerId is the audience. With none named a
 * release build refuses to register there (logged as an ERROR naming the setting) and a developer build pins that
 * relay's first valid certificate, with a warning; the build's placeholder (`pending`) is refused in every build. A
 * relay that serves another relay's certificate, none valid, or one not listing its origin stops the relay calls
 * (registration, heartbeat) — the mesh services keep running — and is logged as an ERROR, until it proves its
 * address again.
 */
std::shared_ptr<pp::node::RelayPins> OpenNodeRelayPins(const pp::node::NodeBootstrapResult& boot,
                                                       std::shared_ptr<pp::node::NodeUpgradeNotice> notice) {
  auto pins = std::make_shared<pp::node::RelayPins>(boot.profile_data_dir);
  // A heartbeat or registration answered 426: one clear ERROR per relay, not a failure each period.
  pins->SetOnUpgradeRequired([notice = std::move(notice)](const std::string& origin) { notice->Note(origin); });
  const pp::node::ServiceEndpointConfig& registration = boot.config.registration;
  std::weak_ptr<pp::node::RelayPins> weak = pins;
  pins->SetOnChanged([weak](const std::string& origin) {
    const auto held = weak.lock();
    const auto pin = held ? held->PinFor(origin) : std::nullopt;
    if (pin && pin->Mismatched()) {
      pp::node::logging::getLogger("pp-node").error
          << "relay identity mismatch: expected " << pin->relay_id.ToString() << ", "
          << pp::node::RelayMismatchName(pin->mismatch)
          << (pin->presented_relay_id.empty() ? std::string() : " " + pin->presented_relay_id.ToString()) << " ("
          << origin << "); relay calls stop (registration.relay_id names the relay)";
    }
  });
  if (registration.base_url.empty()) {
    return pins;
  }
  if (const std::string problem = pp::node::NodeRegistrationIdProblem(registration, pp::node::kDeveloperRelaysAllowed);
      !problem.empty()) {
    // A release build signs nothing for a relay its address names no relay id for (no registration,
    // no heartbeat); the mesh keeps running.
    pp::node::logging::getLogger("pp-node").error << problem;
  } else if (registration.relay_id.empty()) {
    pp::node::logging::getLogger("pp-node").warning
        << "registration.relay_id is not set: the relay at " << registration.base_url
        << " is pinned on its first valid certificate (a developer build; set "
           "registration.relay_id or PP_NODE_REGISTRATION_RELAY_ID)";
    pins->SetFirstUse(
        [relay = registration.base_url](const std::string& origin) { return pp::node::SameRelay(origin, relay); });
  } else if (const auto relay_id = pp::node::RelayId::Parse(registration.relay_id); !relay_id) {
    pp::node::logging::getLogger("pp-node").error << "registration.relay_id is not a relay ID: not used";
  } else if (auto expected = pins->Expect(registration.base_url, *relay_id); !expected) {
    pp::node::logging::getLogger("pp-node").error << "registration.relay_id not used: " << expected.error().message;
  } else if (registration.relay_id == pp::node::CompiledDefaultRelayId() &&
             *pp::node::CompiledDefaultRelayCertificate() != '\0') {
    // The build's certificate for the compiled prod relay: the floor, so the node signs offline at start.
    (void)pins->OfferCertificate(*relay_id, pp::node::CompiledDefaultRelayCertificate(), "the build");
  }
  return pins;
}

/** The directory listing as the mesh has it now: the configured addresses, else the verified public ones, and relays. */
pp::node::MeshListing CurrentMeshListing(const pp::node::NodeBootstrapResult& boot) {
  return pp::node::MeshListingFor(boot.config.mesh.advertise_multiaddrs, boot.mesh->AdvertisedAddresses(),
                                  boot.mesh->AdvertisedRelays());
}

pp::node::NodeHeartbeatDeps MakeHeartbeatDeps(pp::node::NodeBootstrapResult& boot,
                                              std::shared_ptr<pp::node::IRelayAudience> audience) {
  pp::node::NodeHeartbeatDeps deps;
  deps.base_url = boot.config.registration.base_url;
  pp::node::IdentityStore* identity = boot.identity.get();
  pp::node::NodeBootstrapResult* node = &boot;
  deps.identity = [identity]() {
    pp::node::HeartbeatIdentity out;
    if (auto loaded = identity->Get(); loaded && loaded->registered) {
      out.account_id = loaded->account_id;
      out.peer_id = loaded->peer_id;
    }
    return out;
  };
  deps.sign = [identity, audience](const std::string& account_id, const std::string& peer_id, const std::string& state,
                                   int64_t timestamp) -> pp::node::Roe<pp::node::HeartbeatSignature> {
    auto signed_heartbeat = pp::node::SignRelayCommand(
        audience.get(), [identity](const std::vector<uint8_t>& bytes) { return identity->SignBytes(bytes); }, timestamp,
        [&](const std::string& peer, const pp::ExtArea& ext) {
          return pp::node::BuildRelayHeartbeatSignBytes(peer, account_id, peer_id, state, timestamp, ext);
        });
    if (!signed_heartbeat) {
      return signed_heartbeat.error();
    }
    pp::node::Object ext;
    pp::node::WriteExtB64(ext, signed_heartbeat->ext);
    return pp::node::HeartbeatSignature{.sign_version = signed_heartbeat->sign_version,
                                        .audience = signed_heartbeat->audience,
                                        .ext_b64 = ext.getString(pp::node::kExtB64Key).value_or(""),
                                        .signature = signed_heartbeat->signature};
  };
  deps.refused = [audience](const std::string& code) { audience->Refused(code); };
  deps.post = [](const std::string& url, const std::string& body, const std::map<std::string, std::string>& headers,
                 long timeout_s) {
    return pp::node::HttpClient::Post(
        url, body, headers, 64 * 1024,
        pp::node::HttpTimeout{.total_s = timeout_s, .connect_s = std::min(timeout_s, 5L)});
  };
  deps.reregister = [node, audience]() {
    return pp::node::PublishOrRenewMeshNodeListing(node->config, *node->identity, "", CurrentMeshListing(*node),
                                                   audience);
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
/** After a refusal asking again will not change: the registration is tried again once a day. */
constexpr std::chrono::steady_clock::duration kPublishRetryRefused = std::chrono::hours(24);
/** How often the listing is compared with the one published, and the least time between two publishes of a change. */
constexpr std::chrono::steady_clock::duration kListingCheckEvery = std::chrono::seconds(5);
constexpr std::chrono::steady_clock::duration kKnownAskersEvery = std::chrono::minutes(1);
constexpr std::chrono::steady_clock::duration kListingRepublishMin = std::chrono::minutes(1);

/**
 * The wait before the next registration try after `error`: once a day after a permanent refusal (426, a relay older
 * than this node, another identity), else 10 s doubling to 5 min (`first`: the delay itself, not yet doubled).
 */
std::chrono::steady_clock::duration NextPublishRetryDelay(const std::chrono::steady_clock::duration delay,
                                                          const pp::node::Error& error, const bool first) {
  if (pp::node::IsPermanentRelayRefusal(error)) {
    return kPublishRetryRefused;
  }
  if (delay >= kPublishRetryRefused) {
    return kPublishRetryInitial; // the refusal is over: back to the ordinary backoff
  }
  return first ? delay : std::min<std::chrono::steady_clock::duration>(delay * 2, kPublishRetryMax);
}

/** A failed registration, logged unless the pins told the operator already (426: NodeUpgradeNotice). */
void NotePublishFailure(pp::node::logging::Logger& log, const char* what, const pp::node::Error& error) {
  if (!pp::node::IsClientUpgradeRequired(error)) {
    log.warning << what << error.message;
  }
}

/**
 * The owner's status (projects/home-node HN006) as the page and `/status` read it, on the status server's thread: the
 * process's start and version, whether an update is due, the mesh's relayed calls, and what the services tell
 * (FillOwnerStatus, once they run). Thread-safe.
 */
class OwnerStatusSource {
public:
  OwnerStatusSource(pp::node::NodeBootstrapResult* boot, std::shared_ptr<pp::node::NodeUpgradeNotice> notice)
      : boot_(boot),
        notice_(std::move(notice)),
        started_at_ms_(NowUnixMs()),
        calls_today_(started_at_ms_),
        relayed_today_(started_at_ms_) {}

  /**
   * What the running services add; set once they run (and again when they restart). `bounded` asks it to give up
   * after a short wait (the services restarting) and add nothing.
   */
  using Fill = std::function<void(pp::node::NodeOwnerStatus&, bool bounded)>;
  void SetServices(Fill fill) {
    const std::lock_guard<std::mutex> lock(mutex_);
    fill_ = std::move(fill);
  }

  /**
   * The status now. `bounded` (a relay call, on the mesh's work executor): the services' part is left out when they
   * are busy (restarting after a claim), as OWNER_STATUS.md leaves out what can't be read now.
   */
  pp::node::NodeOwnerStatus Now(bool bounded = false) {
    pp::node::NodeOwnerStatus status;
    status.started_at_ms = started_at_ms_;
    status.version = pp::node::AppVersionString();
    status.update_due = notice_->Due();
    Fill fill;
    {
      const std::lock_guard<std::mutex> lock(mutex_);
      if (boot_->mesh) { // the operator snapshot is read off the io lane, as the metrics read it
        if (const auto media = boot_->mesh->OperatorSnapshot().media_relay) {
          status.in_use.calls_now = static_cast<int64_t>(media->active_sessions);
          status.in_use.calls_today = calls_today_.Today(media->sessions_started_total, NowUnixMs());
          status.in_use.relayed_bytes_today = relayed_today_.Today(media->bytes_relayed, NowUnixMs());
        }
      }
      fill = fill_;
    }
    if (fill) { // outside the lock: it takes the services' own
      fill(status, bounded);
    }
    AddOutward(status);
    return status;
  }

  static int64_t NowUnixMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
        .count();
  }

private:
  /** Who the node talks to (HN009, HN010), while its mesh runs: after the services, whose payment and accounts it
   * reads. */
  void AddOutward(pp::node::NodeOwnerStatus& status) const {
    if (!boot_->mesh || !boot_->mesh->IsRunning()) {
      return;
    }
    pp::node::NodePartiesInput in;
    in.outward = boot_->config.outward;
    in.mesh = boot_->mesh->Parties();
    if (boot_->config.mesh.mesh_publish) {
      in.directory = pp::node::UrlHost(boot_->config.registration.base_url);
    }
    if (const auto reach = pp::node::TryParseObject(boot_->mesh->ReachabilityOpsStatusJson())) {
      const pp::node::ReachFacts facts = pp::node::ReachFactsFrom(*reach);
      in.mapping = facts.mapping;
      in.mapping_verified = facts.unverified_mapping.empty();
      in.mapping_address = in.mapping_verified ? facts.address : facts.unverified_mapping;
    }
    if (status.payment) {
      for (const pp::node::NodeOwnerStatus::Payment::Network& network : status.payment->networks) {
        in.payment_networks.push_back(network.id);
      }
    }
    in.accounts = status.in_use.accounts;
    status.outward = pp::node::NodeOwnerStatus::Outward{in.outward, pp::node::NodePartiesFor(in)};
  }

  pp::node::NodeBootstrapResult* boot_;
  std::shared_ptr<pp::node::NodeUpgradeNotice> notice_;
  const int64_t started_at_ms_;
  std::mutex mutex_;
  pp::node::NodeDayCount calls_today_;
  pp::node::NodeDayCount relayed_today_;
  Fill fill_;
};

pp::node::NodeStatusSnapshot MakeSnapshot(pp::node::NodeBootstrapResult& boot) {
  pp::node::NodeStatusSnapshot snap;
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
    // The mesh's host methods (pp-cpp-mesh v11.2), each safe while Amp is down.
    snap.peer_id = boot.mesh->LocalPeerId(); // empty while down: /status leaves peer_id out
    const pp::node::mesh::MeshServing serving = boot.mesh->Serving();
    snap.circuit_relay = serving.circuit_relay;
    snap.media_relay = serving.media_relay;
    snap.dht = serving.dht;
    snap.reachability_json = boot.mesh->ReachabilityOpsStatusJson();
    // "{}" is the mesh's answer while the DHT is down (a running one always says more): /status leaves dht_stats out
    // then, as it did before.
    if (std::string dht = boot.mesh->DhtOpsStatusJson(); dht != "{}") {
      snap.dht_json = std::move(dht);
    }
  }
  return snap;
}

constexpr char kOperatorResetUsage[] =
    "\n  operator reset   With the node stopped: move its data and kept PIN aside into <data dir>/reset-<time>/;\n"
    "                   it starts as a new node (projects/home-node HN003). Any build; no PIN.\n"
    "  operator status  With the node running: its reach, its kind and who it talks to (projects/home-node HN010),\n"
    "                   read from its status server (--status-addr, PP_NODE_STATUS_ADDR; default 127.0.0.1:18518;\n"
    "                   PP_NODE_STATUS_TOKEN when it has one). --json: the whole status. Any build; no PIN.\n";

/** `pp-node operator status`: the running node's `/status`, in words (or as it is, `json`). */
int RunOperatorStatus(const std::string& addr_spec, const bool json) {
  const auto bind = pp::core::ParseStatusHttpBind(addr_spec);
  if (!bind) {
    std::cerr << "pp-node operator status: the status server is off (an empty --status-addr or PP_NODE_STATUS_ADDR)\n";
    return 2;
  }
  // A node that listens on every address answers on loopback too.
  const std::string host = bind->host == "0.0.0.0" ? std::string("127.0.0.1") : bind->host;
  const std::string where = host + ":" + std::to_string(bind->port);
  std::map<std::string, std::string> headers;
  if (const std::string token = EnvOrEmpty("PP_NODE_STATUS_TOKEN"); !token.empty()) {
    headers["Authorization"] = "Bearer " + token;
  }
  const auto got = pp::core::HttpClient::Get("http://" + where + "/status", headers);
  if (!got) {
    std::cerr << "pp-node operator status: no node answers at " << where << " (" << got.error().message
              << "); is it running, with its status server there?\n";
    return 1;
  }
  if (got->status_code != 200) {
    std::cerr << "pp-node operator status: the node at " << where << " answered " << got->status_code
              << (got->status_code == 401 ? " (set PP_NODE_STATUS_TOKEN to its token)" : "") << "\n";
    return 1;
  }
  if (json) {
    std::cout << got->body << "\n";
    return 0;
  }
  const auto status = pp::node::TryParseObject(got->body);
  if (!status) {
    std::cerr << "pp-node operator status: the node at " << where << " answered something other than its status\n";
    return 1;
  }
  if (const pp::node::Object* said = status->getObject("reach")) {
    std::cout << said->getString("text").value_or("");
    if (const auto reason = said->getString("reason")) {
      std::cout << " " << *reason;
    }
    std::cout << "\n";
    if (const auto to_try = said->getString("try")) {
      std::cout << "To try: " << *to_try << "\n";
    }
    if (const auto router = said->getString("router")) {
      std::cout << *router << "\n";
    }
  }
  const std::string parties = pp::node::NodePartiesText(*status);
  std::cout << (parties.empty() ? "Who it talks to is shown once its mesh runs.\n" : parties);
  return 0;
}

#if defined(PP_NODE_HAS_RELAY)
/** An operator command on the node's opened profile (OpenPpNodeProfile); its caller closes the profile after. */
int RunOperatorOnProfile(const pp::node::NodeBootstrapResult& profile, const std::vector<std::string>& args) {
  pp::node::relay::OperatorNode node;
  const auto public_key = profile.identity->GetDeviceMlDsaPublicKey();
  auto typed = public_key ? pp::node::TypedSigningPublicKey(*public_key)
                          : pp::node::Roe<pp::node::ByteVector>(pp::node::Error("no key"));
  auto peer_id = public_key ? pp::crypto::PeerIdFromMlDsaPublicKey(*public_key)
                            : pp::node::Roe<std::string>(pp::node::Error("no key"));
  if (!typed || !peer_id) {
    std::cerr << "pp-node operator: this node has no identity key yet\n";
    return 1;
  }
  node.transport_typed = std::move(*typed);
  node.peer_id = std::move(*peer_id);
  node.relay_dir = profile.profile_data_dir + "/relay";
  node.data_dir = profile.data_dir;
  node.clock = [] { return pp::node::util::NowUnixMs(); };
  node.advertise_addrs = profile.config.mesh.advertise_multiaddrs;
#if defined(PP_NODE_HAS_LEDGER)
  if (args[0] == "ledger-certificate") {
    // The networks the relay reads, found as a start finds them (its settings, then its cards).
    std::vector<std::string> unknown;
    auto settings = pp::node::relay::RelaySettings::Read(
        profile.config.node.getObject("relay"), [](const char* name) -> const char* { return std::getenv(name); },
        &unknown);
    if (!settings) {
      std::cerr << "pp-node operator: " << settings.error().message << "\n";
      return 1;
    }
    std::vector<std::string> problems;
    const auto networks = pp::node::app::PaymentNetworkCards(
        *settings, pp::node::app::PaymentNetworksFolder(*settings, profile.profile_data_dir), &problems);
    return pp::node::app::RunLedgerCertificateCommand(std::vector<std::string>(args.begin() + 1, args.end()),
                                                      node.relay_dir, networks, std::cout, std::cerr);
  }
#endif
#if defined(PP_NODE_HAS_STORE)
  if (args[0] == "store") {
    return pp::node::store::RunStoreOperatorCommand(std::vector<std::string>(args.begin() + 1, args.end()),
                                                    profile.profile_data_dir + "/store", node.clock, std::cout,
                                                    std::cerr);
  }
#endif
  return pp::node::relay::RunOperatorCommand(args, node, std::cout, std::cerr);
}
#endif

/**
 * `pp-node operator …` (projects/node-relay NR012): certify this relay from the shell. The node's own options
 * (`--config`, `--profile`, `--pin`) open its profile as for a start, with the node stopped (the data folder's lock
 * says so otherwise); the rest go to the command. Only a build with the relay role has it.
 */
int RunOperator(int argc, char** argv) {
  std::vector<std::string> args;
  std::string pin;
  std::string profile_override = EnvOrEmpty("PP_NODE_PROFILE");
  std::string status_addr_spec =
      std::string(pp::core::kDefaultStatusHttpBindHost) + ":" + std::to_string(pp::node::kDefaultStatusHttpBindPort);
  if (const char* env_addr = std::getenv("PP_NODE_STATUS_ADDR")) {
    status_addr_spec = env_addr;
  }
  bool json = false;
  for (int i = 2; i < argc; ++i) {
    if (std::strcmp(argv[i], "--status-addr") == 0 && i + 1 < argc) {
      status_addr_spec = argv[++i];
    } else if (std::strcmp(argv[i], "--json") == 0) {
      json = true;
    } else if (std::strcmp(argv[i], "--pin") == 0 && i + 1 < argc) {
      pin = argv[++i];
    } else if (std::strcmp(argv[i], "--profile") == 0 && i + 1 < argc) {
      profile_override = argv[++i];
    } else if (std::strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
      ++i; // LoadNodeConfig reads --config from argv
    } else if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
#if defined(PP_NODE_HAS_RELAY)
      std::cout << pp::node::relay::OperatorUsage();
#endif
#if defined(PP_NODE_HAS_RELAY) && defined(PP_NODE_HAS_LEDGER)
      std::cout << pp::node::app::LedgerCertificateUsage();
#endif
#if defined(PP_NODE_HAS_STORE)
      std::cout << pp::node::store::StoreOperatorUsage();
#endif
      std::cout << kOperatorResetUsage;
      return 0;
    } else {
      args.emplace_back(argv[i]);
    }
  }
  if (args.size() == 1 && args[0] == "status") {
    return RunOperatorStatus(status_addr_spec, json);
  }
  if (args.size() == 1 && args[0] == "reset") {
    pp::node::NodeBootstrapOptions options;
    options.argc = argc;
    options.argv = argv;
    options.profile_override = profile_override;
    auto aside = pp::node::ResetPpNodeData(options);
    if (!aside) {
      std::cerr << "pp-node operator reset: " << aside.error().message << "\n";
      return 1;
    }
    std::cout << "The node's data and kept PIN are now in " << *aside
              << " (kept, not deleted).\nAt its next start it is a new node: a new identity and link, its PIN asked "
                 "again (first-run mode) or given as before.\n";
    return 0;
  }
#if defined(PP_NODE_HAS_RELAY)
  if (args.empty()) {
    std::cerr << pp::node::relay::OperatorUsage() << kOperatorResetUsage;
    return 2;
  }
  pp::node::NodeBootstrapOptions options;
  options.argc = argc;
  options.argv = argv;
  options.pin = pin;
  options.profile_override = profile_override;
  auto opened = pp::node::OpenPpNodeProfile(options);
  if (!opened) {
    std::cerr << "pp-node operator: " << opened.error().message << "\n";
    return 1;
  }
  const int code = RunOperatorOnProfile(*opened, args);
  pp::node::CloseNodeProfile(*opened); // on every way out of the command
  return code;
#else
  std::cerr << "pp-node operator: this build has no relay role (pp-node-plus has it)\n" << kOperatorResetUsage;
  return 2;
#endif
}

} // namespace

int main(int argc, char** argv) {
  // The per-user folder core names its paths by: "pp-browser", as every pp-node so far, so a node's data stays where it
  // is (the default data dir is beside the app's, `<folder>/pp-node`). Before anything reads a path.
  pp::core::SetProductIdentity({.dir_name = "pp-browser"});
  if (argc >= 2 && std::strcmp(argv[1], "operator") == 0) {
    return RunOperator(argc, argv);
  }
  bool debug_mode = false;
  std::string pin;
  // Env defaults; CLI overwrites below (CLI → env → file).
  std::string profile_override = EnvOrEmpty("PP_NODE_PROFILE");
  bool print_status = false;
  bool first_run = pp::core::ParseBoolEnv(EnvOrEmpty("PP_NODE_FIRST_RUN")).value_or(false);
  std::string status_addr_spec =
      std::string(pp::core::kDefaultStatusHttpBindHost) + ":" + std::to_string(pp::node::kDefaultStatusHttpBindPort);
  if (const char* env_addr = std::getenv("PP_NODE_STATUS_ADDR")) {
    status_addr_spec = env_addr;
  }
  std::string status_token = EnvOrEmpty("PP_NODE_STATUS_TOKEN");
  std::string log_level = EnvOrEmpty("PP_NODE_LOG_LEVEL");
  std::string ledger_role = EnvOrEmpty("PP_NODE_LEDGER_ROLE");
  std::string ledger_dir = EnvOrEmpty("PP_NODE_LEDGER_DIR");
  bool child = false;
  const char* secret_on_command_line = nullptr; // --pin or --status-token, which other users of the computer can read
  for (int i = 1; i < argc; ++i) {
    child = child || std::strcmp(argv[i], "--child") == 0;
  }
  if (child) {
    // Standard output is the parent's: lines from its own thread, never holding the node (ChildOutput).
    g_child_output = std::make_unique<pp::node::ChildOutput>(1);
#if !defined(_WIN32)
    std::signal(SIGPIPE, SIG_IGN); // a parent gone from its end of the output does not end the node
#endif
  }

  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--help") == 0 || std::strcmp(argv[i], "-h") == 0) {
      PrintUsage(argv[0]);
      return 0;
    }
    if (std::strcmp(argv[i], "--third-party-notices") == 0) {
      std::cout << pp::node::ThirdPartyNotices();
      return 0;
    }
    if (std::strcmp(argv[i], "--debug") == 0) {
      debug_mode = true;
    } else if (std::strcmp(argv[i], "--child") == 0) {
      // read above
    } else if (std::strcmp(argv[i], "--status") == 0) {
      print_status = true;
    } else if (std::strcmp(argv[i], "--first-run") == 0) {
      first_run = true;
    } else if (std::strcmp(argv[i], "--status-addr") == 0 && i + 1 < argc) {
      status_addr_spec = argv[++i];
    } else if (std::strcmp(argv[i], "--status-token") == 0 && i + 1 < argc) {
      status_token = argv[++i];
      secret_on_command_line = "--status-token";
    } else if (std::strcmp(argv[i], "--pin") == 0 && i + 1 < argc) {
      pin = argv[++i];
      secret_on_command_line = "--pin";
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
      RefuseToParent(pp::node::NodeStartRefusal::kUsage, std::string("unknown argument: ") + argv[i]);
      PrintUsage(argv[0]);
      return 2;
    }
  }

  if (child && secret_on_command_line) {
    // A program as parent gives its secrets in the environment (PP_PIN, PP_NODE_STATUS_TOKEN; docs/CHILD.md).
    const std::string said = std::string("--child does not take ") + secret_on_command_line +
                             ": a command line can be read by the computer's other users; give it in the environment";
    std::cerr << said << "\n";
    RefuseToParent(pp::node::NodeStartRefusal::kUsage, said);
    return 2;
  }
  if (child && print_status) {
    std::cerr << "--child does not go with --status: its standard output carries the child's lines only\n";
    RefuseToParent(pp::node::NodeStartRefusal::kUsage, "--child does not go with --status");
    return 2;
  }
  const auto level = NodeLogLevel(log_level, debug_mode);
  if (!level) {
    std::cerr << "--log-level must be debug, info, warning or error\n";
    RefuseToParent(pp::node::NodeStartRefusal::kUsage, "--log-level must be debug, info, warning or error");
    return 2;
  }
  LedgerRoleSlot ledger;
  if (auto configured = ledger.Configure(ledger_role, ledger_dir); !configured) {
    std::cerr << configured.error().message << "\n";
    RefuseToParent(pp::node::NodeStartRefusal::kConfig, configured.error().message);
    return 2;
  }

  auto root = pp::node::logging::getRootLogger();
  root.setLevel(*level);
  pp::node::logging::setEmitFloor(pp::node::DefaultEmitFloor(debug_mode));

  std::signal(SIGINT, OnSignal);
  std::signal(SIGTERM, OnSignal);
  if (child) {
    // The parent's pipe: its end (the parent closed it, or ended) stops the node as SIGTERM does.
    // A stop that hangs (a standard error nobody reads, a service that does not let go) would keep the data folder's
    // lock from the parent's next start: past the bound the process ends.
    pp::node::WatchParentPipe(
        0,
        [] {
          g_parent_gone.store(true);
          g_stop.store(true);
        },
        pp::node::kChildStopBound, [] { pp::node::EndOverdueStop(); });
  }

  // Which build this is, so a node's log names it. Local only:
  // the relay still gets node_version alone (frozen wire).
  g_services = SplitNames(PP_NODE_SERVICE_NAMES);
  root.info << "pp-node.build edition=" << kEdition << " services=" << JoinNames(g_services)
            << " version=" << pp::node::AppVersionString() << " commit=" << pp::node::BuildCommit()
            << " tag=" << (*pp::node::BuildTag() != '\0' ? pp::node::BuildTag() : "-");

  pp::node::NodeBootstrapOptions options;
  options.argc = argc;
  options.argv = argv;
  options.pin = pin;
  options.profile_override = profile_override;

  // First-run mode (projects/home-node HN003): with no PIN given or kept, the status server serves the home page while
  // the start waits for a PIN; then it stops, and starts again below with the node's status behind the same page.
  pp::core::StatusHttpServer status_http;
  // A home node's status port without a token answers home clients only, its status routes too.
  pp::node::NodeHomePage home_page({}, {}, first_run && status_token.empty());
  const auto page = [&home_page](const pp::core::StatusHttpRequest& request) { return home_page.Handle(request); };
  if (first_run) {
    if (pp::node::NodeHomePage::BridgeSuspected(pp::node::NodeHomePage::InContainer(),
                                                pp::node::NodeHomePage::OwnIpv4Addresses())) {
      // A heuristic (projects/home-node HN003's detail): there the router and the home network are hidden from it.
      root.warning << "this container seems to be on a bridge network: give it the host's network (Docker: "
                      "network_mode: host); its page refuses clients from container networks";
      home_page.SetBridgeSuspected(true);
    }
    const auto bind = pp::core::ParseStatusHttpBind(status_addr_spec);
    if (!bind) {
      root.error << "--first-run needs the status server: set --status-addr (e.g. 0.0.0.0:18518)";
      RefuseToParent(pp::node::NodeStartRefusal::kUsage, "--first-run needs the status server (--status-addr)");
      return 2;
    }
    options.ask_pin =
        [&](bool new_pin, const pp::node::KeptPinPlace& place,
            const pp::node::NodeBootstrapOptions::TryPinFn& try_pin) -> pp::node::Roe<pp::node::SecretText> {
      pp::core::StatusHttpAuthConfig auth;
      auth.bearer_token = status_token;
      // Before the node starts: its status as nothing runs yet.
      pp::core::StatusHttpHost waiting;
      waiting.status = [] { return pp::node::NodeStatusObject({}); };
      waiting.health = [] { return pp::node::NodeHealthObject(false); };
      if (auto started = status_http.Start(*bind, std::move(auth), std::move(waiting), page); !started) {
        return started.error();
      }
      root.info << "first-run mode: " << (new_pin ? "set" : "enter") << " the node's PIN on its page, http://"
                << ::pp::logging::LogAddress(status_http.BoundEndpoint())
                << "/ (by the box's address or .local name on the home network)";
      if (pp::core::IsLoopbackStatusBindHost(bind->host)) {
        root.warning << "first-run page on loopback only: set --status-addr 0.0.0.0:18518 to reach it from the home "
                        "network";
      }
      auto asked = home_page.AskPin(new_pin, place, try_pin, [] { return g_stop.load(); });
      status_http.Stop();
      if (asked) {
        root.info << "first-run mode: PIN set and kept at " << place.path;
      }
      return asked;
    };
  }

  auto boot = pp::node::BootstrapPpNode(options);
  if (!boot) {
    if (g_stop.load() && first_run) {
      // The first-run wait for a PIN is the one step a stop cuts short: a failure of any other step is its own.
      root.info << "pp-node stopped: " << boot.error().message;
      return 0;
    }
    root.error << "pp-node bootstrap failed: " << boot.error().message;
    RefuseToParent(pp::node::StartRefusalOf(boot.error()), boot.error().message);
    return 1;
  }
  if (g_parent_gone.load()) {
    // Standard input had ended by now (a service started it with --child, or its input is /dev/null): not a crash.
    root.info << "pp-node stopping: its standard input ended (--child: the parent closed its pipe, or ended)";
    ShutdownNode(*boot);
    return 0;
  }
  if (first_run) {
    pp::node::NodeBootstrapResult* booted = &(*boot);
    home_page.SetRunning(
        MakeSnapshot(*boot).peer_id,
        boot->pin_file.empty()
            ? pp::node::KeptPinPlace{}
            : pp::node::KeptPinPlace{boot->pin_file, pp::node::KeptPinInsideDataDir(boot->pin_file, boot->data_dir)},
        [booted]() -> pp::node::NodeHomePage::Reach {
          const auto reach = pp::node::TryParseObject(MakeSnapshot(*booted).reachability_json);
          if (!reach) {
            return {};
          }
          return {reach->getString("status").value_or(""), pp::node::ReachFactsFrom(*reach)};
        });
  }

  // A service this build lacks keeps its data and is not served; another build serves it again (NR001).
  // NR001's rule 4: asking for a service this build lacks fails the start; a section without an ask is ignored.
  const std::vector<std::string> known_services = SplitNames(PP_NODE_KNOWN_SERVICE_NAMES);
  pp::node::ApplyPpNodeServiceEnvOverlays(boot->config, known_services);
  auto asks = pp::node::CheckPpNodeServiceAsks(boot->config, g_services, known_services);
  if (!asks) {
    root.error << asks.error().message;
    RefuseToParent(pp::node::NodeStartRefusal::kConfig, asks.error().message);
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
    boot->mesh->RunReachabilityProbeBlocking(); // waits for the climb the mesh started
    auto snap = MakeSnapshot(*boot);
    auto root_obj = pp::node::TryParseObject(snap.reachability_json);
    pp::node::Object out = root_obj ? std::move(*root_obj) : pp::node::Object{};
    out.set("host_running", snap.host_running);
    out.set("dht", snap.dht);
    if (!snap.dht_json.empty()) {
      if (auto dht = pp::node::TryParseObject(snap.dht_json)) {
        out.set("dht_stats", *dht);
      }
    }
    std::cout << pp::node::DumpJson(out) << std::endl;
    ShutdownNode(*boot);
    return 0;
  }

  const auto upgrade_notice = std::make_shared<pp::node::NodeUpgradeNotice>();
  const std::shared_ptr<pp::node::RelayPins> relay_pins = OpenNodeRelayPins(*boot, upgrade_notice);
  // The owner's status (home-node HN006), read by the page and `/status`; the services join it once they run.
  const auto owner_status = std::make_shared<OwnerStatusSource>(&(*boot), upgrade_notice);
  if (first_run) {
    home_page.SetOwnerStatus(
        [owner_status]() { return pp::node::OwnerStatusLines(owner_status->Now(), OwnerStatusSource::NowUnixMs()); });
  }
  const std::shared_ptr<pp::node::IRelayAudience> relay_audience =
      relay_pins->AudienceFor(boot->config.registration.base_url);
  // Operator metrics for /metrics; goes before the mesh stops.
  pp::node::NodeMetricsCollectors node_metrics = pp::node::RegisterNodeMetrics(*boot);
  // Heartbeat runs only where the operator turned it on and this node publishes itself to a mesh directory
  // (opt-in: it tells the directory when the node is up and from where).
  std::optional<pp::node::NodeHeartbeat> heartbeat;
  if (boot->config.mesh.mesh_publish && boot->config.mesh.mesh_heartbeat &&
      !boot->config.registration.base_url.empty()) {
    heartbeat.emplace(MakeHeartbeatDeps(*boot, relay_audience));
  }
  if (auto bind = pp::core::ParseStatusHttpBind(status_addr_spec)) {
    pp::core::StatusHttpAuthConfig auth;
    auth.bearer_token = status_token;
    if (status_token.empty() && !pp::core::IsLoopbackStatusBindHost(bind->host)) {
      // Anyone who reaches the port reads /status and /metrics. A firewall may be all that
      // stands in front of it; set PP_NODE_STATUS_TOKEN (a refusal here is planned once deploys do).
      root.warning << "status HTTP on " << ::pp::logging::LogAddress(bind->host)
                   << " without a token: set PP_NODE_STATUS_TOKEN";
    }
    pp::node::NodeBootstrapResult* boot_ptr = &(*boot);
    // Lab only (pp_local_test.sh --suite dht): GET /dht/find?peer_id=… starts a DHT lookup.
    pp::node::NodeStatusActions actions;
    if (const char* lab_find = std::getenv("PP_NODE_LAB_DHT_FIND"); lab_find && std::string(lab_find) == "1") {
      actions.dht_find = [boot_ptr](const std::string& peer_id) {
        if (!boot_ptr->mesh) {
          return false;
        }
        // The mesh's lookup host method (pp-cpp-mesh v12): the record, registering nothing. A DHT that is down answers
        // NotStarted at once, on this thread (the request is refused); anything else answers later, on the io lane.
        auto asked = std::make_shared<std::atomic<bool>>(false);
        auto refused = std::make_shared<std::atomic<bool>>(false);
        boot_ptr->mesh->FindPeerRecord(peer_id, [peer_id, asked,
                                                 refused](pp::node::mesh::MeshHost::PeerRecordRoe found) {
          auto log = pp::node::logging::getLogger("pp-node");
          if (found) {
            log.info << "lab dht find " << ::pp::logging::LogId(peer_id) << " found from_cache=" << found->from_cache;
          } else if (!asked->load() && found.error().GetCode() == pp::node::mesh::AmpDhtProtocol::Err::NotStarted) {
            refused->store(true); // the DHT is down: no lookup started
          } else {
            log.info << "lab dht find " << ::pp::logging::LogId(peer_id) << " failed: " << found.error().message;
          }
        });
        asked->store(true);
        return !refused->load();
      };
    }
    // State control steers the node: loopback binds only. Draining (or retiring) makes every service take nothing new
    // and say so in its replies, so clients go elsewhere; heartbeat or not; with one, the directory hears it too.
    if (pp::core::IsLoopbackStatusBindHost(bind->host)) {
      pp::node::NodeHeartbeat* hb = heartbeat ? &*heartbeat : nullptr;
      actions.set_state = [hb, boot_ptr](const std::string& state) {
        const auto parsed = pp::node::ParseHeartbeatState(state);
        if (!parsed || (hb && !hb->SetState(*parsed))) {
          return false;
        }
        if (boot_ptr->mesh) {
          boot_ptr->mesh->OwnLoad().SetDraining(state != "active");
        }
        return true;
      };
    }
    pp::core::StatusHttpHost host;
    host.status = [boot_ptr, owner_status]() {
      pp::node::NodeStatusSnapshot snap = MakeSnapshot(*boot_ptr);
      snap.owner_status = owner_status->Now();
      return pp::node::NodeStatusObject(snap);
    };
    host.health = [boot_ptr]() { return pp::node::NodeHealthObject(boot_ptr->mesh && boot_ptr->mesh->IsRunning()); };
    host.routes = pp::node::NodeStatusRoutes(actions);
    if (auto started = status_http.Start(
            *bind, std::move(auth), std::move(host),
            first_run ? pp::core::StatusHttpServer::PageFn(page) : pp::core::StatusHttpServer::PageFn{});
        !started) {
      root.error << "status HTTP failed: " << started.error().message;
      RefuseToParent(pp::node::NodeStartRefusal::kStatusPort, "status HTTP failed: " + started.error().message);
      ShutdownNode(*boot);
      return 1;
    }
  } else if (!status_addr_spec.empty()) {
    root.error << "invalid --status-addr (use host:port, or empty to disable)";
    RefuseToParent(pp::node::NodeStartRefusal::kUsage, "invalid --status-addr (use host:port, or empty to disable)");
    ShutdownNode(*boot);
    return 2;
  }

  // Each service advertises the protocols it serves itself (MeshHost::AdvertiseProtocols; node-services SV007).
  if (auto started = ledger.Start(*boot); !started) {
    root.error << "ledger role failed to start: " << started.error().message;
    RefuseToParent(pp::node::NodeStartRefusal::kStart, "ledger role failed to start: " + started.error().message);
    status_http.Stop();
    node_metrics.Reset();
    ShutdownNode(*boot);
    return 1;
  }

  NodeServicesSlot node_services;
  // The home page reads the claim from the services on its own thread, while this loop may restart them after a claim.
  std::timed_mutex services_mu;
  node_services.SetOwnerStatus([owner_status, boot_ptr = &(*boot)]() {
    pp::node::ReachFacts reach;
    if (boot_ptr->mesh) {
      if (const auto parsed = pp::node::TryParseObject(boot_ptr->mesh->ReachabilityOpsStatusJson())) {
        reach = pp::node::ReachFactsFrom(*parsed);
      }
    }
    return pp::node::OwnerStatusAnswer(owner_status->Now(/*bounded=*/true), reach, OwnerStatusSource::NowUnixMs());
  });
  if (auto started = node_services.Start(*boot); !started) {
    root.error << "node service failed to start: " << started.error().message;
    RefuseToParent(pp::node::StartRefusalOf(started.error()),
                   "node service failed to start: " + started.error().message);
    ledger.Stop();
    status_http.Stop();
    node_metrics.Reset();
    ShutdownNode(*boot);
    return 1;
  }
  owner_status->SetServices([&](pp::node::NodeOwnerStatus& status, bool bounded) {
    std::unique_lock<std::timed_mutex> lock(services_mu, std::defer_lock);
    if (!bounded) {
      lock.lock();
    } else if (!lock.try_lock_for(std::chrono::milliseconds(500))) {
      return; // restarting: the answer goes without the services' part
    }
    node_services.FillOwnerStatus(status);
  });
  if (first_run) {
    home_page.SetClaim(
        [&]() {
          const std::lock_guard<std::timed_mutex> lock(services_mu);
          return node_services.ClaimCodes();
        },
        [&]() {
          const std::lock_guard<std::timed_mutex> lock(services_mu);
          return node_services.Owner();
        });
  }

  // The directory's calls (registration, heartbeat): only for a listed node (home-node HN009), and none for a day after
  // the directory answered 426 (HN011: the node reads no client-compat of its own). The mesh runs on either way.
  const bool listed = boot->config.mesh.mesh_publish;
  bool relay_calls_allowed = listed && !upgrade_notice->CallsHeld();

  // Publish/renew the mesh_node listing (mesh_publish): its addresses and its relays. A failed first publish is
  // retried with backoff below until the node is registered; a changed listing is published again (home-node hn5).
  pp::node::MeshListing published_listing;
  auto publish_listing = [&]() -> pp::node::Roe<bool> {
    pp::node::MeshListing listing = CurrentMeshListing(*boot);
    auto published =
        pp::node::PublishOrRenewMeshNodeListing(boot->config, *boot->identity, "", listing, relay_audience);
    if (published) {
      published_listing = std::move(listing); // an empty one too: a listing that appears later is published
      if (*published) {
        upgrade_notice->Cleared(); // the directory took it: nothing is due or held
      }
    }
    return published;
  };
  std::chrono::steady_clock::duration publish_retry_delay = kPublishRetryInitial;
  auto publish_retry_due = std::chrono::steady_clock::now();
  bool publish_pending = !relay_calls_allowed;
  if (relay_calls_allowed) {
    if (auto published = publish_listing(); !published) {
      NotePublishFailure(root, "mesh directory publish skipped/failed: ", published.error());
      publish_pending = true;
      publish_retry_delay = NextPublishRetryDelay(publish_retry_delay, published.error(), true);
      publish_retry_due += publish_retry_delay;
    }
  }

  root.info << "pp-node running (SIGINT/SIGTERM to stop)";
  auto last_mesh_publish = std::chrono::steady_clock::now();
  auto last_listing_check = last_mesh_publish;
  // HN007: no new media relay work while the node is reached only through a public node; as configured otherwise.
  auto last_reach_check = last_mesh_publish;
  // Under `mesh.media_relay_strangers` never, the media relay admits the devices of the relay's owner and members, and
  // takes no new work until the first set is in place (StartOrgSeedServices left it so).
  pp::node::NodeMediaRelayMembers media_relay_members(boot->config.media_relay_strangers);
  bool media_relay_serving = boot->config.mesh.capabilities.media_relay && media_relay_members.Ready();
  bool reach_check_now = false;
  std::optional<size_t> media_relay_members_logged;
  // The askers the DHT knows (pp-cpp-mesh docs/DHT.md § 8.3) and the media relay's members: the devices of the relay's
  // owner and members, looked at now and every minute after (read again only when they changed); kept as they were
  // when they cannot be read.
  std::optional<std::chrono::steady_clock::time_point> last_known_askers;
  // MeshPump drives the mesh (the only driver); this loop only schedules node chores.
  // `--child`: the claim code on standard output while the relay can be claimed, read once a second (docs/CHILD.md).
  std::optional<pp::node::ChildClaimCodeLines> claim_lines;
  if (g_child_output) {
    claim_lines.emplace(
        [&]() {
          const std::lock_guard<std::timed_mutex> lock(services_mu);
          return node_services.ChildClaimCode();
        },
        [](std::string line) { g_child_output->Put(std::move(line)); });
  }
  std::optional<std::chrono::steady_clock::time_point> last_claim_poll;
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
    pp::node::Roe<bool> restarted = false;
    {
      const std::lock_guard<std::timed_mutex> lock(services_mu);
      restarted = node_services.RestartIfClaimed(*boot);
    }
    if (!restarted) {
      root.error << "node services failed to start again after the claim: " << restarted.error().message;
      exit_code = 1;
      break;
    } else if (*restarted) {
      root.info << "claimed: the relay now serves as " << node_services.Owner().value_or("?") << "'s";
      last_known_askers.reset(); // its owner's devices are known from now on
    }
    const auto now = std::chrono::steady_clock::now();
    if (claim_lines && (!last_claim_poll || now - *last_claim_poll >= std::chrono::seconds(1))) {
      last_claim_poll = now;
      claim_lines->Poll();
    }
    if (const bool allowed = listed && !upgrade_notice->CallsHeld(); allowed != relay_calls_allowed) {
      relay_calls_allowed = allowed;
      if (allowed) { // a day after a 426: one more try now
        publish_pending = true;
        publish_retry_delay = kPublishRetryInitial;
        publish_retry_due = now;
      }
    }
    if (relay_calls_allowed && publish_pending && now >= publish_retry_due) {
      if (auto published = publish_listing(); published) {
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
      if (auto published = publish_listing(); !published) {
        NotePublishFailure(root, "mesh directory renew failed: ", published.error());
      }
    }
    if (!last_known_askers || now - *last_known_askers >= kKnownAskersEvery) {
      last_known_askers = now;
      // No services_mu: it keeps other threads off the services while this loop restarts them, and only this loop
      // does. The relay reads its registrations again only when they changed, which can take a while at a large count.
      auto held = node_services.HeldDevicePeerIds();
      // Only where the media relay is served: the mesh builds its server whenever Amp is up, and a set pushed there
      // would say members on a node that serves no calls.
      if (boot->mesh && boot->config.mesh.capabilities.media_relay &&
          pp::node::PushMediaRelayMembers(*boot->mesh, media_relay_members, held)) {
        reach_check_now = true; // the first set is in place: serve from now, as reach allows
      }
      if (const auto count = media_relay_members.Count(); count && *count != media_relay_members_logged) {
        media_relay_members_logged = *count;
        root.info << "media relay: serves " << *count
                  << " member device(s) and the people in their calls (mesh.media_relay_strangers never)";
      }
      if (held) {
        boot->known_askers->Set(std::move(*held));
      }
    }
    if (reach_check_now || now - last_reach_check >= kListingCheckEvery) {
      reach_check_now = false;
      last_reach_check = now;
      if (boot->connectivity) { // the helpers the relayed rung parks on, at their current addresses
        boot->connectivity->SetHopPolicy(pp::node::NodeHopPolicy(boot->mesh->EffectiveSeeds()));
      }
      const pp::node::mesh::ReachPath path = boot->mesh->OperatorSnapshot().reachability.verdict.path;
      const bool serve = pp::node::MediaRelayServesOn(boot->config.mesh.capabilities.media_relay,
                                                      pp::node::mesh::ReachPathKey(path)) &&
                         media_relay_members.Ready();
      if (serve != media_relay_serving && boot->mesh->SetMediaRelayServeInbound(serve)) {
        media_relay_serving = serve;
        root.info << (serve ? "media relay: serving new sessions (reached directly)"
                            : "media relay: no new sessions while reached only through a public node (HN007)");
      }
    }
    // A listing that changed (a mapping found or lost, relays parked or dropped) goes to the directory again, at most
    // once a minute; a failure retries with backoff like the first publish.
    if (boot->config.mesh.mesh_publish && relay_calls_allowed && !publish_pending &&
        now - last_listing_check >= kListingCheckEvery && now - last_mesh_publish >= kListingRepublishMin) {
      last_listing_check = now;
      if (CurrentMeshListing(*boot) != published_listing) {
        last_mesh_publish = now;
        if (auto published = publish_listing(); !published) {
          NotePublishFailure(root, "mesh directory publish of a changed listing failed: ", published.error());
          publish_pending = true;
          publish_retry_delay = NextPublishRetryDelay(kPublishRetryInitial, published.error(), true);
          publish_retry_due = now + publish_retry_delay;
        }
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }

  root.info << "pp-node shutting down";
  if (heartbeat && relay_calls_allowed) {
    heartbeat->SendFinal(); // before the mesh stops; bounded by a short timeout
  }
  if (g_parent_gone.load()) {
    root.info << "pp-node stopping: its standard input ended (--child: the parent closed its pipe, or ended)";
  }
  owner_status->SetServices({}); // the status server may still read it: not from stopped services
  {
    const std::lock_guard<std::timed_mutex> lock(services_mu);
    node_services.Stop(); // before the mesh stops, like the ledger role
  }
  ledger.Stop(); // its protocols withdrawn, its thread joined — before the mesh stops
  status_http.Stop();
  node_metrics.Reset();
  ShutdownNode(*boot);
  return exit_code;
}
