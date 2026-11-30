#include "domain/relay/RelayService.h"

#include "domain/relay/RelayIdentity.h"

#include "common/Utilities.h"

#include <utility>

namespace pbr::relay {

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
  const auto deps = mesh.ChatDeps();
  if (!mesh.Amp() || !deps) {
    return Error("relay: the mesh is not started");
  }
  if (!options.settings.certificate.empty()) {
    const int64_t now = options.clock ? options.clock() : util::NowUnixMs();
    auto certificate = LoadRelayCertificate(options.settings.certificate, deps->io.local_peer_id, now);
    if (!certificate) {
      return certificate.error();
    }
    certificate_ = std::move(certificate.value());
  }
  calls_.Add("relay_identity", [certificate = certificate_](const std::string&, const Object&) {
    return RelayIdentityAnswer(certificate.get());
  });
  mesh_ = &mesh;
  options_ = std::move(options);
  started_ = true;
  return {};
}

Roe<void> RelayService::Serve() {
  if (!started_ || endpoint_.Serving()) {
    return {};
  }
  const auto deps = mesh_->ChatDeps();
  if (!deps) {
    return Error("relay: the mesh is not started");
  }
  if (auto served = endpoint_.Start(*deps, calls_); !served) {
    return served;
  }
  Advertise({kRelayProtocolId});
  return {};
}

void RelayService::Stop() {
  if (endpoint_.Serving()) {
    Advertise({});
    endpoint_.Stop();
  }
  started_ = false;
  certificate_.reset();
  calls_ = RelayCallRouter{};
  mesh_ = nullptr;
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

} // namespace pbr::relay
