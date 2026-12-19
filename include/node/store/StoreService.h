#pragma once

#include "node/relay/Periodic.h"
#include "node/relay/RelayService.h"
#include "node/store/BlobFiles.h"
#include "node/store/RelayStore.h"
#include "node/store/StoreDb.h"
#include "node/store/StoreEndpoint.h"
#include "node/store/StoreSettings.h"

#include "common/Error.h"
#include "common/metrics/MetricsRegistry.h"
#include "mesh/host/MeshHost.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/**
 * The store, a service the relay serves (projects/store ST015; node-services SV007). It runs only while the relay role
 * does and its settings enable it; then it opens its state (`<profile dir>/store`: StoreDb and BlobFiles), deletes an
 * earlier run's files no row names, adds its calls to the role's (RelayStore, and its part of the owner's revokes),
 * serves its bytes on `/pp/relay-store/1.0.0` (StoreEndpoint) and advertises that protocol, and tells the role its
 * limits (`offers`' `limits.store`). Its upkeep: the sweeper every 10 minutes, and the scrubber, paced at
 * `scrub_bytes_per_s` so every blob is read back within `scrub_days`.
 *
 * Each account's `usage` carries the reach hint: the mesh's last reachability verdict (direct or mapped: `direct`;
 * relayed: `punch_only`; else `unknown`) and when it was measured, and the relay's end (its provider's end notice).
 *
 * Lifecycle: Start after the relay role, before it serves; Stop before it.
 */
class StoreService {
public:
  static constexpr std::chrono::minutes kSweepInterval{10};
  /** How often the scrubber reads a share of `scrub_bytes_per_s` (that rate times this, a run). */
  static constexpr std::chrono::seconds kScrubInterval{10};
  /** How long the reach hint is kept before the mesh is asked again. */
  static constexpr std::chrono::seconds kReachRefresh{10};

  struct Options {
    /** The service's own directory: `<profile dir>/store`. Created only when it runs. */
    std::string work_dir;
    StoreSettings settings;
    /** Epoch milliseconds; empty: the system clock. */
    std::function<int64_t()> clock;
  };

  StoreService() = default;
  ~StoreService(); // Stop
  StoreService(const StoreService&) = delete;
  StoreService& operator=(const StoreService&) = delete;

  /**
   * Starts the store when `relay` runs and the settings enable it (else does nothing): refuses a state from a newer
   * build. `relay` and `mesh` must outlive Stop.
   */
  Roe<void> Start(relay::RelayService& relay, mesh::MeshHost& mesh, Options options);
  /** Withdraws the protocol, stops serving and the upkeep, and closes the state. Idempotent. */
  void Stop();

  bool Started() const { return started_; }

  /** What the owner's status page says of the store (projects/store DESIGN § 11). */
  struct View {
    StoreTotals totals;
    /** The node's budget (`max_total_bytes`). */
    uint64_t budget_bytes = 0;
    /** Past the budget, or the disk at or below the reserve. */
    bool full = false;
    /** When the last scrub cycle began and ended (0: none yet), Unix ms. */
    int64_t scrub_started_ms = 0;
    int64_t scrub_done_ms = 0;
    /** How peers reach the node, as the contract says it: `direct`, `punch_only` or `unknown`. */
    std::string reach = "unknown";
  };
  /** None while it doesn't run, or its state can't be read. */
  std::optional<View> Status() const;

private:
  struct Reach;
  void Sweep();
  void Scrub();

  bool started_ = false;
  Options options_;
  mesh::MeshHost* mesh_ = nullptr;
  std::shared_ptr<StoreDb> db_;
  std::shared_ptr<BlobFiles> files_;
  std::unique_ptr<StoreEndpoint> endpoint_;
  std::shared_ptr<Reach> reach_;
  /** The relay's limits holder, where the store set its own; cleared at Stop. */
  std::shared_ptr<relay::RelayLimitsNow> relay_limits_;
  mesh::MeshRegistration advertised_;
  std::unique_ptr<RelayStore> calls_;
  std::function<relay::RelayStanding(const std::string&)> standing_;
  std::mutex scrub_mu_;
  std::atomic<uint64_t> scrub_bytes_read_{0};
  std::atomic<uint64_t> scrub_chunks_lost_{0};
  std::atomic<uint64_t> scrub_trees_rebuilt_{0};
  relay::Periodic sweeper_;
  relay::Periodic scrubber_;
  ScopedMetricsCollector metrics_;
};

} // namespace pp::node::store
