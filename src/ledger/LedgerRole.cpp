#include "node/ledger/LedgerRole.h"

#include "ledger/network/AmpLedgerServer.h"
#include "ledger/server/RoleRunner.h"

#include <atomic>
#include <filesystem>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace pp::node::ledger {
using namespace ::pp::core;

struct LedgerRole::Impl {
  std::unique_ptr<::pp::ledger::RoleRunner> runner;
  std::thread thread;
  std::atomic<bool> listening{false};
  mutable std::mutex mu;
  std::optional<std::string> failure;
  /** The ledger's protocols in the node's advertisement, while bound (under mu). */
  mesh::MeshRegistration advertised;
};

std::optional<LedgerRole::Role> LedgerRole::RoleNamed(const std::string& name) {
  if (name == "relay") {
    return Role::Relay;
  }
  if (name == "miner") {
    return Role::Miner;
  }
  return std::nullopt;
}

LedgerRole::LedgerRole() : impl_(std::make_unique<Impl>()) {}

LedgerRole::~LedgerRole() {
  Stop();
}

Roe<void> LedgerRole::Start(mesh::MeshHost& mesh, Options options) {
  if (impl_->runner) {
    return Error("ledger role already started");
  }
  // The ledger takes the mesh's guest view only (pp-ledger lib-v2.0.0; pp-cpp-mesh MeshHost::AmpGuest): none while Amp
  // is down.
  auto guest = mesh.AmpGuest();
  if (!guest) {
    return Error("ledger role: the mesh is not started");
  }
  std::error_code ec;
  std::filesystem::create_directories(options.work_dir, ec);
  if (ec) {
    return Error("ledger role: cannot create work directory " + options.work_dir + ": " + ec.message());
  }

  ::pp::ledger::RoleRunner::Options run;
  run.role =
      options.role == Role::Miner ? ::pp::ledger::RoleRunner::Role::Miner : ::pp::ledger::RoleRunner::Role::Relay;
  run.workDir = std::move(options.work_dir);
  run.host = ::pp::ledger::network::HostedAmpRuntime::Host{*guest, [&mesh]() { return mesh.AmpListenMultiaddr(); }};
  // The mesh refuses opens for protocols nothing serves: advertise the ledger's only while bound.
  run.onListening = [&mesh, impl = impl_.get()](const bool listening) {
    impl->listening = listening;
    mesh::MeshRegistration advertised =
        listening ? mesh.AdvertiseProtocols(::pp::ledger::network::AmpLedgerServer::protocolIds())
                  : mesh::MeshRegistration{};
    std::lock_guard lock(impl->mu);
    std::swap(impl->advertised, advertised); // the old one goes, after the lock
  };
  impl_->runner = std::make_unique<::pp::ledger::RoleRunner>(std::move(run));
  impl_->thread = std::thread([impl = impl_.get()]() {
    const auto ran = impl->runner->run();
    if (impl->runner->stopRequested()) {
      return;
    }
    // It runs until stopped: anything else is a failure the node reports.
    std::lock_guard lock(impl->mu);
    impl->failure = ran.isOk() ? "the ledger role ended" : ran.error().message;
  });
  return {};
}

void LedgerRole::Stop() {
  if (!impl_->runner) {
    return;
  }
  impl_->runner->stop();
  if (impl_->thread.joinable()) {
    impl_->thread.join();
  }
  impl_->runner.reset();
  mesh::MeshRegistration advertised; // a runner that never said it stopped listening: withdrawn here
  std::lock_guard lock(impl_->mu);
  std::swap(impl_->advertised, advertised);
}

bool LedgerRole::Listening() const {
  return impl_->listening;
}

std::optional<std::string> LedgerRole::Failure() const {
  std::lock_guard lock(impl_->mu);
  return impl_->failure;
}

} // namespace pp::node::ledger
