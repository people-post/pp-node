#include "node/store/StoreReachHint.h"

#include <cstdint>
#include <string>

namespace pp::node::store {

void FillReachHint(StoreUsage& usage, const std::string_view reachability_json) {
  usage.reach = "unknown";
  usage.reach_checked_at = 0;
  const auto reach = TryParseObject(std::string(reachability_json));
  if (!reach) {
    return;
  }
  const std::string path = reach->getString("path").value_or("");
  if (path == "direct" || path == "mapped") {
    usage.reach = "direct";
  } else if (path == "relayed") {
    usage.reach = "punch_only";
  } else {
    return;
  }
  usage.reach_checked_at = reach->getIf<int64_t>("evidence_at_ms").value_or(0);
}

} // namespace pp::node::store
