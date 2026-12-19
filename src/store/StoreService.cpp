#include "node/store/StoreService.h"

#include "node/store/StoreScrubber.h"
#include "node/store/StoreSweeper.h"

#include "common/Logger.h"
#include "common/Utilities.h"
#include "core/net/RelayStoreTransfer.h"

#include <filesystem>
#include <system_error>
#include <utility>

namespace pp::node::store {
using namespace ::pp::core;
namespace {

auto Log() {
  return logging::getLogger("pp-node");
}

} // namespace

/**
 * The reach hint (projects/store DESIGN § 7): the mesh's last climb, kept while a new one runs and moved only when its
 * measurement changes, so `reach_checked_at` is when it was measured, not when it was asked.
 */
struct StoreService::Reach {
  mesh::MeshHost* mesh = nullptr;
  std::function<int64_t()> clock;
  std::mutex mu;
  std::chrono::steady_clock::time_point asked{};
  std::chrono::steady_clock::time_point measured{};
  std::string reach = "unknown";
  int64_t checked_at = 0;

  void Fill(StoreUsage& usage) {
    const auto now = std::chrono::steady_clock::now();
    const std::lock_guard<std::mutex> lock(mu);
    if (mesh && (asked == std::chrono::steady_clock::time_point{} || now - asked >= kReachRefresh)) {
      asked = now;
      const mesh::ReachabilitySnapshot snap = mesh->OperatorSnapshot().reachability;
      if (snap.verdict.path != mesh::ReachPath::Unknown && snap.measured_at != measured) {
        measured = snap.measured_at;
        const int64_t ago = std::chrono::duration_cast<std::chrono::milliseconds>(now - snap.measured_at).count();
        checked_at = (clock ? clock() : util::NowUnixMs()) - ago;
        switch (snap.verdict.path) {
          case mesh::ReachPath::Direct:
          case mesh::ReachPath::Mapped:
            reach = "direct";
            break;
          case mesh::ReachPath::Relayed:
            reach = "punch_only";
            break;
          default:
            reach = "unknown";
            break;
        }
      }
    }
    usage.reach = reach;
    usage.reach_checked_at = checked_at;
  }
};

StoreService::~StoreService() {
  Stop();
}

Roe<void> StoreService::Start(relay::RelayService& relay, mesh::MeshHost& mesh, Options options) {
  if (started_) {
    return Error("store already started");
  }
  if (!relay.Started() || !options.settings.enabled) {
    return {};
  }
  const relay::RelayRegistrations* registrations = relay.Registrations();
  auto guest = mesh.AmpGuest();
  if (!registrations || !guest) {
    return Error("store: the relay role or the mesh is not running");
  }
  const std::string dir = options.work_dir;
  StoreDb::Options db_options;
  db_options.limits = options.settings.Limits(static_cast<int64_t>(relay.GraceS()));
  db_options.clock = options.clock;
  db_options.disk_free = [dir]() -> std::optional<uint64_t> {
    std::error_code ec;
    const auto space = std::filesystem::space(dir, ec);
    return ec ? std::nullopt : std::optional<uint64_t>(space.available);
  };
  auto db = StoreDb::Open(dir, std::move(db_options));
  if (!db) {
    return db.error();
  }
  auto files = BlobFiles::Open((std::filesystem::path(dir) / "blobs").string());
  if (!files) {
    return files.error();
  }
  db_ = std::shared_ptr<StoreDb>(std::move(*db));
  files_ = std::shared_ptr<BlobFiles>(std::move(*files));
  standing_ = [&relay](const std::string& account) { return relay.StandingOf(account); };

  // An earlier run's files that no row names (a blob row goes before its files).
  StoreSweeper sweeper(*db_, *files_, standing_);
  if (auto orphans = sweeper.SweepOrphans(); !orphans) {
    Log().warning << "store: deleting an earlier run's files: " << orphans.error().message;
  } else if (*orphans > 0) {
    Log().info << "store: deleted the files of " << *orphans << " blob(s) no longer held";
  }

  reach_ = std::make_shared<Reach>();
  reach_->mesh = &mesh;
  reach_->clock = options.clock;
  const std::optional<std::string> owner = relay.Owner();

  endpoint_ = std::make_unique<StoreEndpoint>(StoreEndpoint::Deps{.db = db_,
                                                                  .files = files_,
                                                                  .registrations = *registrations,
                                                                  .standing = standing_,
                                                                  .audience = relay.Audience(),
                                                                  .owner = owner,
                                                                  .direct = {},
                                                                  .clock = options.clock});
  std::function<void(std::function<void()>)> run_work;
  if (auto work = mesh.Executors().work) {
    run_work = [work = std::move(work)](std::function<void()> task) { work->Post(std::move(task)); };
  }
  if (auto served = endpoint_->Start(*guest, std::move(run_work)); !served) {
    endpoint_.reset();
    files_.reset();
    db_.reset();
    return served;
  }
  calls_ = std::make_unique<RelayStore>(RelayStore::Deps{
      .db = db_,
      .registrations = *registrations,
      .standing = standing_,
      .audience = relay.Audience(),
      .owner = owner,
      .anyone_by = options.settings.anyone_by,
      .direct = [guest = *guest](pp::amp::LinkHandle link) { return StoreEndpoint::DirectLink(guest, link); },
      .fill_usage =
          [reach = reach_, relay = &relay](StoreUsage& usage) {
            reach->Fill(usage);
            usage.ends_at = relay->EndsAt().value_or(0);
          },
      .clock = options.clock});
  calls_->AddTo(relay.Calls());
  calls_->FollowRevokes();
  advertised_ = mesh.AdvertiseProtocols({std::string(kRelayStoreProtocol)});

  // What `offers` reports (relay-payment RP009): an account's limits, the values in force.
  relay_limits_ = relay.Limits();
  if (relay_limits_) {
    relay_limits_->SetStore(OfferedStoreLimits(db_->Limits(), options.settings.anyone_by));
  }

  mesh_ = &mesh;
  options_ = std::move(options);
  sweeper_.Start(kSweepInterval, [this] { Sweep(); }, /*now=*/true);
  scrubber_.Start(kScrubInterval, [this] { Scrub(); });
  metrics_ = ScopedMetricsCollector(MetricsRegistry::Global(), [this](MetricsRegistry& r) {
    const auto view = Status();
    if (!view) {
      return;
    }
    const StoreTotals& t = view->totals;
    const char* blobs = "Blobs the store keeps, by state";
    r.Gauge("pp_store_blobs", blobs, {{"state", "pending"}}).Set(static_cast<double>(t.pending));
    r.Gauge("pp_store_blobs", blobs, {{"state", "damaged"}}).Set(static_cast<double>(t.damaged));
    r.Gauge("pp_store_blobs", blobs, {{"state", "complete"}}).Set(static_cast<double>(t.blobs - t.pending - t.damaged));
    r.Gauge("pp_store_withheld", "Blobs the operator withholds (kept marked after their bytes are gone)")
        .Set(static_cast<double>(t.withheld));
    r.Gauge("pp_store_bytes", "Bytes of every blob, each counted once (the budget is node.store.max_total_bytes)")
        .Set(static_cast<double>(t.bytes));
    r.Gauge("pp_store_full", "1 when nothing new fits: past the budget, or the disk at its reserve")
        .Set(view->full ? 1.0 : 0.0);
    const char* holds = "Holds, by kind";
    r.Gauge("pp_store_holds", holds, {{"kind", "expiring"}}).Set(static_cast<double>(t.holds_expiring));
    r.Gauge("pp_store_holds", holds, {{"kind", "until_released"}}).Set(static_cast<double>(t.holds - t.holds_expiring));
    r.Gauge("pp_store_holds_public", "Holds anyone may read (read: anyone)").Set(static_cast<double>(t.holds_public));
    r.Gauge("pp_store_damaged_chunks", "Chunks found damaged, waiting for a holder's put")
        .Set(static_cast<double>(t.damaged_chunks));
    r.Gauge("pp_store_reports", "Reports of public blobs waiting for the operator").Set(static_cast<double>(t.reports));
    const char* read = "Bytes read today (UTC), by reader";
    r.Gauge("pp_store_read_bytes_today", read, {{"reader", "accounts"}})
        .Set(static_cast<double>(t.read_bytes_accounts));
    r.Gauge("pp_store_read_bytes_today", read, {{"reader", "strangers"}})
        .Set(static_cast<double>(t.read_bytes_strangers));
    if (endpoint_) {
      r.Gauge("pp_store_transfers", "Puts and gets open now").Set(static_cast<double>(endpoint_->Transfers()));
    }
    r.Gauge("pp_store_scrub_cycle_started_seconds", "When the scrubber's last cycle began (Unix seconds; 0: none)")
        .Set(static_cast<double>(view->scrub_started_ms / 1000));
    r.Gauge("pp_store_scrub_cycle_done_seconds",
            "When the scrubber last read every blob back (Unix seconds; 0: not yet)")
        .Set(static_cast<double>(view->scrub_done_ms / 1000));
    r.Counter("pp_store_scrub_bytes_read_total", "Bytes the scrubber read back").Mirror(scrub_bytes_read_.load());
    r.Counter("pp_store_scrub_chunks_lost_total", "Chunks the scrubber found no longer matching")
        .Mirror(scrub_chunks_lost_.load());
    r.Counter("pp_store_scrub_trees_rebuilt_total", "Trees the scrubber rebuilt from their bytes")
        .Mirror(scrub_trees_rebuilt_.load());
  });
  started_ = true;
  return {};
}

void StoreService::Sweep() {
  StoreSweeper sweeper(*db_, *files_, standing_);
  auto counts = sweeper.Sweep();
  if (!counts) {
    Log().error << "store: sweep: " << counts.error().message;
    return;
  }
  if (counts->holds_ended || counts->blobs_deleted) {
    Log().info << "store: sweep ended " << counts->holds_ended << " hold(s), deleted " << counts->blobs_deleted
               << " blob(s), settled " << counts->accounts_settled << " account(s)";
  }
}

void StoreService::Scrub() {
  const std::lock_guard<std::mutex> lock(scrub_mu_);
  const uint64_t budget = static_cast<uint64_t>(options_.settings.scrub_bytes_per_s) *
                          static_cast<uint64_t>(std::chrono::seconds(kScrubInterval).count());
  const int64_t cycle_ms = options_.settings.scrub_days * 24 * 3600 * 1000;
  StoreScrubber scrubber(db_, files_);
  auto counts = scrubber.Run(budget, cycle_ms);
  if (!counts) {
    Log().error << "store: scrub: " << counts.error().message;
    return;
  }
  scrub_bytes_read_ += counts->bytes_read;
  scrub_chunks_lost_ += counts->chunks_lost;
  scrub_trees_rebuilt_ += counts->trees_rebuilt;
  if (counts->chunks_lost || counts->trees_rebuilt) {
    Log().warning << "store: scrub found " << counts->chunks_lost << " damaged chunk(s) and rebuilt "
                  << counts->trees_rebuilt << " tree(s); holders repair the chunks by put";
  }
  if (counts->cycle_done) {
    Log().info << "store: scrub read every blob back";
  }
}

std::optional<StoreService::View> StoreService::Status() const {
  if (!db_) {
    return std::nullopt;
  }
  auto totals = db_->Totals();
  if (!totals) {
    return std::nullopt;
  }
  View view;
  view.totals = *totals;
  view.budget_bytes = db_->Limits().max_total_bytes;
  view.full = db_->Full().valueOr(false);
  if (auto place = db_->ScrubPlaceNow()) {
    view.scrub_started_ms = place->cycle_started_ms;
    view.scrub_done_ms = place->cycle_done_ms;
  }
  if (reach_) {
    StoreUsage usage;
    reach_->Fill(usage);
    view.reach = usage.reach;
  }
  return view;
}

void StoreService::Stop() {
  metrics_.Reset();
  scrubber_.Stop();
  sweeper_.Stop();
  advertised_.Release(); // withdrawn before the endpoint stops answering
  if (endpoint_) {
    endpoint_->Stop();
  }
  if (relay_limits_) {
    relay_limits_->SetStore(std::nullopt);
    relay_limits_.reset();
  }
  started_ = false;
  endpoint_.reset();
  calls_.reset();
  reach_.reset();
  files_.reset();
  db_.reset();
  mesh_ = nullptr;
}

} // namespace pp::node::store
