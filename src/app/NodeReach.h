#pragma once

#include <string>
#include <string_view>

namespace pp::node {

/**
 * HN007: the media relay takes new work as configured, except while the node is reached only through a public node
 * (`path` is pp-cpp-mesh's ReachPathKey: `relayed`). Call media through a relayed home node would cross the public node
 * twice; its calls go direct after a punch, or take the path calls already take.
 */
bool MediaRelayServesOn(bool configured, std::string_view path);

/** HN008: what the page and the status say of the node's reach, in the owner's words. */
struct ReachWords {
  /** `direct` (the mesh's direct and mapped paths), `public_node` (relayed), `not_reachable`, `checking`. */
  std::string answer;
  /** The answer as a sentence: "Reachable directly.", "Reachable through a public node.", "Not reachable." */
  std::string text;
  /** Why it is not reached directly, in one sentence; empty when it is, or while it checks. */
  std::string reason;
  /** One thing the owner can try; empty when nothing is needed. */
  std::string to_try;
};

/** The words for a verdict: `path` and `reason` are pp-cpp-mesh's ReachPathKey and ReachReasonKey (empty: none). */
ReachWords ReachWordsFor(std::string_view path, std::string_view reason);

} // namespace pp::node
