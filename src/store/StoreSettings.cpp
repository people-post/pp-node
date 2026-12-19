#include "node/store/StoreSettings.h"

namespace pp::node::store {
using namespace ::pp::core;
namespace {

constexpr const char* kService = "store";

} // namespace

Roe<StoreSettings> StoreSettings::Read(const Object* section, const Env& env, std::vector<std::string>* unknown) {
  StoreSettings s;
  if (auto r = relay::ReadServiceBool(kService, section, env, "enabled", s.enabled); !r) {
    return r.error();
  }
  struct Bounded {
    const char* key;
    int64_t min;
    int64_t max;
    int64_t* out;
  };
  for (const Bounded& b :
       {Bounded{"quota_bytes", kMiB, kPiB, &s.quota_bytes}, Bounded{"owner_quota_bytes", 0, kPiB, &s.owner_quota_bytes},
        Bounded{"max_blob_bytes", 0, kPiB, &s.max_blob_bytes},
        Bounded{"max_total_bytes", 16 * kMiB, kPiB, &s.max_total_bytes},
        Bounded{"disk_reserve_bytes", 0, kTiB, &s.disk_reserve_bytes},
        Bounded{"max_hold_days", 0, 36500, &s.max_hold_days}, Bounded{"max_pending", 1, 100, &s.max_pending},
        Bounded{"pending_hours", 1, 168, &s.pending_hours},
        Bounded{"read_bytes_per_day", 0, kPiB, &s.read_bytes_per_day},
        Bounded{"public_read_bytes_per_day", 0, kPiB, &s.public_read_bytes_per_day},
        Bounded{"public_peer_read_bytes_per_day", 0, kPiB, &s.public_peer_read_bytes_per_day},
        Bounded{"scrub_days", 1, 365, &s.scrub_days},
        Bounded{"scrub_bytes_per_s", 64 * 1024, kGiB, &s.scrub_bytes_per_s}}) {
    if (auto r = relay::ReadServiceInt(kService, section, env, b.key, b.min, b.max, *b.out); !r) {
      return r.error();
    }
  }
  std::string anyone_by(AnyoneByName(s.anyone_by));
  if (auto r = relay::ReadServiceString(kService, section, env, "anyone_by", anyone_by); !r) {
    return r.error();
  }
  if (anyone_by == "nobody") {
    s.anyone_by = AnyoneBy::kNobody;
  } else if (anyone_by == "owner") {
    s.anyone_by = AnyoneBy::kOwner;
  } else if (anyone_by == "accounts") {
    s.anyone_by = AnyoneBy::kAccounts;
  } else {
    return Error("node.store.anyone_by must be nobody, owner or accounts, not \"" + anyone_by + "\"");
  }
  relay::UnknownServiceKeys(
      section,
      {"enabled", "quota_bytes", "owner_quota_bytes", "max_blob_bytes", "max_total_bytes", "disk_reserve_bytes",
       "max_hold_days", "max_pending", "pending_hours", "read_bytes_per_day", "anyone_by", "public_read_bytes_per_day",
       "public_peer_read_bytes_per_day", "scrub_days", "scrub_bytes_per_s"},
      unknown);
  return s;
}

StoreLimits StoreSettings::Limits(const int64_t grace_s) const {
  StoreLimits limits;
  limits.quota_bytes = static_cast<uint64_t>(quota_bytes);
  limits.owner_quota_bytes = static_cast<uint64_t>(owner_quota_bytes);
  limits.max_blob_bytes = static_cast<uint64_t>(max_blob_bytes);
  limits.max_total_bytes = static_cast<uint64_t>(max_total_bytes);
  limits.disk_reserve_bytes = static_cast<uint64_t>(disk_reserve_bytes);
  limits.max_hold_s = max_hold_days * 24 * 3600;
  limits.max_pending = static_cast<uint64_t>(max_pending);
  limits.pending_s = pending_hours * 3600;
  limits.read_bytes_per_day = static_cast<uint64_t>(read_bytes_per_day);
  limits.grace_s = grace_s;
  limits.public_read_bytes_per_day = static_cast<uint64_t>(public_read_bytes_per_day);
  limits.public_peer_read_bytes_per_day = static_cast<uint64_t>(public_peer_read_bytes_per_day);
  return limits;
}

std::string StoreSettings::Describe() const {
  if (!enabled) {
    return "off (node.store.enabled)";
  }
  std::string text =
      "on, " + relay::DescribeBytes(quota_bytes) + " per account, " + relay::DescribeBytes(max_total_bytes) +
      " in all, " + relay::DescribeBytes(disk_reserve_bytes) + " of disk kept free, holds " +
      (max_hold_days ? "up to " + std::to_string(max_hold_days) + " days" : std::string("of any length"));
  text += ", public blobs by " + std::string(AnyoneByName(anyone_by));
  text += ", every blob read back within " + std::to_string(scrub_days) + " days";
  return text;
}

} // namespace pp::node::store
