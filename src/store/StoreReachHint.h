#pragma once

#include "core/net/RelayStore.h"

#include <string_view>
#include "node/Names.h"

namespace pp::node::store {
using namespace ::pp::core;

/**
 * The reach hint in an account's `usage` (projects/store DESIGN § 7), from the mesh's reachability status
 * (MeshHost::ReachabilityOpsStatusJson): `reach` is `direct` for a direct or mapped path, `punch_only` for a relayed one,
 * else `unknown` (unreachable, not climbed yet, or a status that does not parse); `reach_checked_at` is the verdict's
 * `evidence_at_ms`, the time of the last evidence from outside (a helper's probe that passed, or a link an outsider
 * opened unasked), 0 when there has been none. Read at each call: the mesh keeps its last verdict while a new climb
 * runs, so the hint follows each verdict as soon as the mesh has it.
 */
void FillReachHint(StoreUsage& usage, std::string_view reachability_json);

} // namespace pp::node::store
