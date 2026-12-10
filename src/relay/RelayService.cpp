#include "node/relay/RelayService.h"

#include "relay/RelayIdentity.h"
#include "relay/RelayOperator.h"

#include "common/Utilities.h"

#include <filesystem>
#include <utility>

namespace pp::node::relay {
using namespace ::pp::core;

RelayService::~RelayService() {
  Stop();
}

Roe<void> RelayService::Start(mesh::MeshHost& mesh, Options options) {
  if (started_) {
    return Error("relay already started");
  }
  if (!options.settings.enabled) {
    return {};
  }
  const std::string local_peer_id = mesh.LocalPeerId();
  if (!mesh.IsRunning() || local_peer_id.empty()) {
    return Error("relay: the mesh is not started");
  }
  // The certificate set, else the one `pp-node operator install` put in the role's folder (NR012).
  std::string certificate_path = options.settings.certificate;
  if (const std::string installed = (std::filesystem::path(options.work_dir) / kRelayCertificateFileName).string();
      certificate_path.empty() && std::filesystem::exists(installed)) {
    certificate_path = installed;
  }
  if (!certificate_path.empty()) {
    const int64_t now = options.clock ? options.clock() : util::NowUnixMs();
    auto certificate = LoadRelayCertificate(certificate_path, local_peer_id, now);
    if (!certificate) {
      return certificate.error();
    }
    certificate_ = std::move(certificate.value());
  }
  calls_.Add("relay_identity", [certificate = certificate_](const std::string&, const Object&) {
    return RelayIdentityAnswer(certificate.get());
  });
  owner_ = certificate_ ? RelayCertificateOwner(*certificate_) : std::nullopt;
  auto store = RegistrationStore::Open(options.work_dir, options.clock);
  if (!store) {
    return store.error();
  }
  RelayRegistrations::Options registration_options;
  audience_ = local_peer_id;
  registration_options.audience = audience_;
  registration_options.relay_id = certificate_ ? certificate_->relay_id.ToString() : std::string();
  registration_options.owner = owner_;
  registration_options.clock = options.clock;
  registration_options.certificate = certificate_;
  // The relay signs its owner's receipts with the signing key its certificate certifies (PROVIDER_RECEIPT.md § Who
  // signs); another key, or none, signs nothing.
  if (certificate_) {
    auto sign = RelayReceiptSigner(options.work_dir, *certificate_);
    if (!sign) {
      return sign.error();
    }
    signs_receipts_ = static_cast<bool>(*sign);
    registration_options.sign = std::move(*sign);
  }
  registration_store_ = std::shared_ptr<RegistrationStore>(std::move(*store));
  registrations_ = std::make_unique<RelayRegistrations>(registration_store_, std::move(registration_options));
  // Upkeep: challenges, registrations and receipt revokes past their time go every few minutes, not only at the next
  // start.
  upkeep_.Start(std::chrono::minutes(10), [store = registration_store_]() { (void)store->Expire(); });
  metrics_ = ScopedMetricsCollector(MetricsRegistry::Global(), [store = registration_store_](MetricsRegistry& r) {
    if (const auto count = store->CountRegistrations()) {
      r.Gauge("pp_relay_registrations", "Accounts registered at this relay").Set(static_cast<double>(*count));
    }
  });
  registrations_->AddCalls(calls_);
  mesh_ = &mesh;
  options_ = std::move(options);
  started_ = true;
  return {};
}

Roe<void> RelayService::Serve() {
  if (!started_ || endpoint_.Serving()) {
    return {};
  }
  if (!mesh_->IsRunning() || mesh_->LocalPeerId().empty()) {
    return Error("relay: the mesh is not started");
  }
  connectivity_ = std::make_unique<mesh::MeshConnectivity>();
  mesh::MeshConnectivityDeps deps;
  deps.mesh = [mesh = mesh_]() { return mesh; };
  connectivity_->SetDeps(std::move(deps));
  connectivity_->Wire();
  if (auto served = endpoint_.Start(*connectivity_, calls_); !served) {
    Unwire();
    return served;
  }
  Advertise({core::kRpcRelayProtocolId});
  return {};
}

void RelayService::Stop() {
  if (endpoint_.Serving()) {
    Advertise({});
    endpoint_.Stop();
  }
  Unwire();
  started_ = false;
  metrics_.Reset();
  upkeep_.Stop();
  signs_receipts_ = false;
  registrations_.reset();
  registration_store_.reset();
  owner_.reset();
  audience_.clear();
  certificate_.reset();
  calls_ = RelayCallRouter{};
  mesh_ = nullptr;
}

void RelayService::Unwire() {
  if (!connectivity_) {
    return;
  }
  connectivity_->InvalidateAsyncOps(); // the port first: Amp's port needs its runtime
  connectivity_->Clear();
  connectivity_.reset();
}

std::optional<std::string> RelayService::Failure() const {
  return std::nullopt;
}

void RelayService::Advertise(std::vector<std::string> protocols) {
  if (options_.advertise) {
    options_.advertise(std::move(protocols));
  } else if (mesh_) {
    mesh_->SetAppProtocols(std::move(protocols));
  }
}

} // namespace pp::node::relay
