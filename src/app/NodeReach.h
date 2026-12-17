#pragma once

#include <string_view>

namespace pp::node {

/**
 * HN007: the media relay takes new work as configured, except while the node is reached only through a public node
 * (`path` is pp-cpp-mesh's ReachPathKey: `relayed`). Call media through a relayed home node would cross the public node
 * twice; its calls go direct after a punch, or take the path calls already take.
 */
bool MediaRelayServesOn(bool configured, std::string_view path);

} // namespace pp::node
