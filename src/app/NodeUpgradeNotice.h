#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>

namespace pp::node {

/**
 * Whether this pp-node is due an update, and what it then holds back (projects/home-node HN011). A relay answered its
 * registration or heartbeat `426 client_upgrade_required` (RelayPins' SetOnUpgradeRequired): the operator reads one
 * clear ERROR per relay per run, not a generic failure each period, and the node makes no further call to the
 * directory for a day (CallsHeld), then tries once a day; a call that goes through again clears it. The node reads no
 * client-compat of its own: the `426` says the same at the moment it matters. The owner's status page reads Due()
 * (HN006). Thread-safe.
 */
class NodeUpgradeNotice {
public:
  /** How long a `426` holds the directory's calls back. */
  static constexpr int64_t kHoldMs = 24LL * 60 * 60 * 1000;

  /** `steady_ms`: a monotonic clock (none: the steady clock). */
  explicit NodeUpgradeNotice(std::function<int64_t()> steady_ms = {});

  /** A `426` from `origin`: holds the calls back for kHoldMs; logs Message(`origin`) as an ERROR the first time. */
  bool Note(const std::string& origin);
  /** "this pp-node is too old for the relay at <origin>: upgrade it". */
  static std::string Message(const std::string& origin);

  /** True within kHoldMs of the last `426`: no call to the directory (registration, heartbeat). */
  bool CallsHeld() const;
  /** A call to the directory went through: nothing is due or held any more. */
  void Cleared();

  /** Why an update is due, as a sentence for the owner; empty: none known. */
  std::string Due() const;

private:
  int64_t Now() const;

  std::function<int64_t()> steady_ms_;
  mutable std::mutex mutex_;
  std::set<std::string> noted_;
  std::string first_noted_;
  /** The steady ms of the last `426`; 0: none. */
  int64_t last_noted_ms_ = 0;
};

} // namespace pp::node
