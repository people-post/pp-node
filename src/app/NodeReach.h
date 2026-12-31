#pragma once

#include "common/Value.h"
#include "mesh/connectivity/MeshConnectivity.h"
#include "mesh/host/MeshBootstrap.h"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "node/Names.h"

namespace pp::node {

/**
 * HN007: the media relay takes new work as configured, except while the node is reached only through a public node
 * (`path` is pp-cpp-mesh's ReachPathKey: `relayed`). Call media through a relayed home node would cross the public node
 * twice; its calls go direct after a punch, or take the path calls already take.
 */
bool MediaRelayServesOn(bool configured, std::string_view path);

/** What the mesh's reachability status says (pp-cpp-mesh's keys), as the words are built from it. */
struct ReachFacts {
  /** ReachPathKey: `direct`, `mapped`, `relayed`, `unreachable`, `unknown` (empty: not known yet). */
  std::string path;
  /** ReachReasonKey; empty: none. */
  std::string reason;
  /** ReachBasisKey: `probed`, `configured`, `seen`, `none` (empty: not given). */
  std::string basis;
  /** Unix ms of the last evidence from outside; 0: none. */
  int64_t evidence_at_ms = 0;
  /** The router mapping's protocol (`upnp`, `nat_pmp`, `pcp`); empty: none. */
  std::string mapping;
  /** The verdict's address (the mapped one on the mapped path). */
  std::string address;
  /** A mapping nobody verified (a climb with no helper); empty: none. */
  std::string unverified_mapping;
};

/** The facts from the mesh's status JSON (MeshHost::ReachabilityOpsStatusJson). */
ReachFacts ReachFactsFrom(const Object& reach);

/** HN008: what the page and the status say of the node's reach, in the owner's words. */
struct ReachWords {
  /** `direct` (the mesh's direct and mapped paths), `public_node` (relayed), `not_reachable`, `checking`, and
   * `not_known` (no helper checks it and nobody reached it from outside yet; HN010). */
  std::string answer;
  /** The answer as a sentence: "Reachable directly.", "Reachable through a public node.", "Not reachable." */
  std::string text;
  /** Why it is not reached directly, in one sentence; empty when it is, or while it checks. */
  std::string reason;
  /** One thing the owner can try; empty when nothing is needed. */
  std::string to_try;
  /** The router's port held open for the node, as a sentence (HN010); empty when none is. */
  std::string router;
};

/** The words for a verdict: `path` and `reason` are pp-cpp-mesh's ReachPathKey and ReachReasonKey (empty: none). */
ReachWords ReachWordsFor(std::string_view path, std::string_view reason);
/** The words for the facts: as above, and a configured address's basis (HN010) and the router's port. */
ReachWords ReachWordsFor(const ReachFacts& facts);

/**
 * HN007's relayed rung: the hop policy the node gives its mesh (MeshConnectivity::SetHopPolicy). Each of its helpers
 * (HN009: the configured seeds among MeshHost::EffectiveSeeds, never a node only the directory listed) is a seed and a
 * rendezvous, so a node reached neither directly nor through a router mapping parks on them, and an introducer, so a
 * punch toward it can be coordinated. A seed without a PeerId is left out: nothing can park on it. Without this policy
 * (no helpers) the park surface is empty and such a node is reachable only at its own address.
 */
mesh::MeshHopPolicy NodeHopPolicy(const std::vector<mesh::MeshSeed>& seeds);

/**
 * The Amp UDP port the mesh binds for `mesh.amp_udp_port`: 0 (unset, or below 0) is a port the system picks, which a
 * reopen may trade for another; any other value is exactly that port, which the mesh binds as a named port — a reopen
 * keeps it or fails, it never moves. Past 65535 there is no such port: nothing (the node does not start).
 */
std::optional<uint16_t> AmpUdpPortFor(int configured);

} // namespace pp::node
