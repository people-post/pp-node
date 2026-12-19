#include "node/store/StoreOperatorCommand.h"

#include "node/relay/ServiceSettings.h"
#include "node/store/BlobFiles.h"
#include "node/store/StoreDb.h"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <optional>

namespace pp::node::store {
using namespace ::pp::core;
namespace {

namespace fs = std::filesystem;

std::string Bytes(const uint64_t bytes) {
  return relay::DescribeBytes(static_cast<int64_t>(bytes));
}

std::string UtcText(const int64_t unix_ms) {
  const std::time_t t = static_cast<std::time_t>(unix_ms / 1000);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  char text[32];
  std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M UTC", &tm);
  return text;
}

struct Args {
  std::string command;
  std::vector<std::string> positional;
  std::optional<std::string> account;
  bool remove = false;
  std::string error;
};

Args Parse(const std::vector<std::string>& args) {
  Args parsed;
  for (size_t i = 0; i < args.size(); ++i) {
    const std::string& a = args[i];
    if (a == "--account") {
      if (i + 1 >= args.size()) {
        parsed.error = "--account needs a value";
      } else {
        parsed.account = args[++i];
      }
    } else if (a == "--delete") {
      parsed.remove = true;
    } else if (a.rfind("--", 0) == 0) {
      parsed.error = "unknown option " + a;
    } else if (parsed.command.empty()) {
      parsed.command = a;
    } else {
      parsed.positional.push_back(a);
    }
  }
  return parsed;
}

std::optional<BlobId> IdArg(const Args& args, std::ostream& err) {
  if (args.positional.size() != 1) {
    err << args.command << " needs one blob id\n" << StoreOperatorUsage();
    return std::nullopt;
  }
  auto id = BlobId::Parse(args.positional[0]);
  if (!id) {
    err << "not a blob id: " << args.positional[0] << "\n";
  }
  return id;
}

int Summary(StoreDb& db, std::ostream& out, std::ostream& err) {
  auto totals = db.Totals();
  if (!totals) {
    err << totals.error().message << "\n";
    return 1;
  }
  const StoreTotals& t = *totals;
  out << t.blobs << " blob(s), " << Bytes(t.bytes) << ": " << (t.blobs - t.pending - t.damaged) << " complete, "
      << t.pending << " pending, " << t.damaged << " damaged (" << t.damaged_chunks << " chunk(s) to repair)\n"
      << t.holds << " hold(s): " << t.holds_expiring << " with an end, " << t.holds_public << " public\n"
      << t.withheld << " withheld, " << t.reports << " report(s) waiting\n";
  if (auto place = db.ScrubPlaceNow(); place && place->cycle_started_ms) {
    out << "scrub: cycle began " << UtcText(place->cycle_started_ms)
        << (place->cycle_done_ms ? ", last read every blob back " + UtcText(place->cycle_done_ms) : std::string())
        << "\n";
  }
  return 0;
}

int Accounts(const Args& args, StoreDb& db, std::ostream& out, std::ostream& err) {
  if (args.account) {
    std::optional<BlobId> after;
    size_t shown = 0;
    do {
      auto page = db.List(*args.account, after, 500);
      if (!page) {
        err << page.error().message << "\n";
        return 1;
      }
      for (const StoreHoldRow& row : page->rows) {
        out << "  " << row.blob_id.ToString() << " " << Bytes(row.byte_length) << " " << StoreStateName(row.state)
            << (row.read == StoreRead::kAnyone ? ", public" : "")
            << (row.until ? ", until " + UtcText(row.until) : std::string(", until released")) << "\n";
        ++shown;
      }
      after = page->next;
    } while (after);
    if (shown == 0) {
      out << "  no holds\n";
    }
    return 0;
  }
  auto accounts = db.Accounts();
  if (!accounts) {
    err << accounts.error().message << "\n";
    return 1;
  }
  for (const std::string& account : *accounts) {
    auto use = db.UseOf(account);
    if (!use) {
      err << use.error().message << "\n";
      return 1;
    }
    out << "  " << account << ": " << use->holds << " hold(s), " << Bytes(use->bytes_held) << " (" << use->pending
        << " pending), " << Bytes(use->read_bytes_today) << " read today\n";
  }
  if (accounts->empty()) {
    out << "  no account keeps anything\n";
  }
  return 0;
}

int Reports(StoreDb& db, std::ostream& out, std::ostream& err) {
  auto reports = db.Reports(static_cast<size_t>(StoreDb::kMaxReports));
  if (!reports) {
    err << reports.error().message << "\n";
    return 1;
  }
  for (const StoreReport& r : *reports) {
    out << "  " << UtcText(r.at_ms) << " " << r.blob_id.ToString() << " from " << r.peer_id << ": " << r.reason << "\n";
  }
  if (reports->empty()) {
    out << "  no reports\n";
  }
  return 0;
}

int Withhold(const Args& args, StoreDb& db, const std::string& dir, std::ostream& out, std::ostream& err) {
  const auto id = IdArg(args, err);
  if (!id) {
    return 2;
  }
  if (auto done = db.Withhold(*id); !done) {
    err << done.error().message << "\n";
    return 1;
  }
  out << "withheld " << id->ToString() << ": its reads and new holds answer blob_withheld\n";
  if (!args.remove) {
    return 0;
  }
  auto ended = db.EndHoldsOf(*id);
  auto gone = ended ? db.TakeUnheld() : Roe<std::vector<BlobId>>(ended.error());
  if (!gone) {
    err << gone.error().message << "\n";
    return 1;
  }
  auto files = BlobFiles::Open((fs::path(dir) / "blobs").string());
  for (const BlobId& unheld : *gone) {
    if (files) {
      (void)(*files)->Remove(unheld);
    }
  }
  out << "ended " << *ended << " hold(s); its bytes are deleted (the next start's sweep takes what is left)\n";
  return 0;
}

} // namespace

std::string StoreOperatorUsage() {
  return "  store                        what the store keeps: blobs by state, bytes, holds, reports waiting\n"
         "  store accounts [--account <id>]\n"
         "                               each account's holds and bytes; with --account, its holds\n"
         "  store purge <account>        end every hold of the account, and its grace\n"
         "  store reports                reports of public blobs, newest first\n"
         "  store dismiss <blob_id>      drop a blob's reports (looked at, kept as it is)\n"
         "  store withhold <blob_id> [--delete]\n"
         "                               its reads and new holds answer blob_withheld; --delete deletes its bytes\n"
         "  store unwithhold <blob_id>   serve it again\n";
}

int RunStoreOperatorCommand(const std::vector<std::string>& args, const std::string& store_dir,
                            const std::function<int64_t()>& clock, std::ostream& out, std::ostream& err) {
  const Args parsed = Parse(args);
  if (!parsed.error.empty()) {
    err << parsed.error << "\n" << StoreOperatorUsage();
    return 2;
  }
  static const std::vector<std::string> kCommands = {"",        "accounts", "purge",     "reports",
                                                     "dismiss", "withhold", "unwithhold"};
  if (std::find(kCommands.begin(), kCommands.end(), parsed.command) == kCommands.end()) {
    err << "unknown store command " << parsed.command << "\n" << StoreOperatorUsage();
    return 2;
  }
  if (!fs::exists(fs::path(store_dir) / StoreDb::kFileName)) {
    out << "no store kept: it has not run on this node\n";
    return parsed.command.empty() || parsed.command == "accounts" || parsed.command == "reports" ? 0 : 1;
  }
  StoreDb::Options options;
  options.clock = clock;
  auto db = StoreDb::Open(store_dir, std::move(options));
  if (!db) {
    err << db.error().message << "\n";
    return 1;
  }
  StoreDb& store = **db;
  if (parsed.command.empty()) {
    return Summary(store, out, err);
  }
  if (parsed.command == "accounts") {
    return Accounts(parsed, store, out, err);
  }
  if (parsed.command == "reports") {
    return Reports(store, out, err);
  }
  if (parsed.command == "purge") {
    if (parsed.positional.size() != 1) {
      err << "purge needs one account id\n" << StoreOperatorUsage();
      return 2;
    }
    auto purged = store.Purge(parsed.positional[0]);
    if (!purged) {
      err << purged.error().message << "\n";
      return 1;
    }
    out << "ended " << *purged << " hold(s) of " << parsed.positional[0]
        << " and its grace; the bytes nobody else holds go at the next start\n";
    return 0;
  }
  if (parsed.command == "withhold") {
    return Withhold(parsed, store, store_dir, out, err);
  }
  const auto id = IdArg(parsed, err);
  if (!id) {
    return 2;
  }
  if (parsed.command == "dismiss") {
    if (auto done = store.DropReports(*id); !done) {
      err << done.error().message << "\n";
      return 1;
    }
    out << "dropped the reports of " << id->ToString() << "\n";
    return 0;
  }
  if (auto done = store.Unwithhold(*id); !done) { // unwithhold
    err << done.error().message << "\n";
    return 1;
  }
  out << "serving " << id->ToString() << " again\n";
  return 0;
}

} // namespace pp::node::store
