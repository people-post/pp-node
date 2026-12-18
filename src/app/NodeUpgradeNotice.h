#pragma once

#include <mutex>
#include <set>
#include <string>

namespace pp::node {

/**
 * Whether this pp-node is due an update, and why. A relay answered its heartbeat or registration `426
 * client_upgrade_required` (RelayPins' SetOnUpgradeRequired): the operator reads one clear ERROR per relay per run, not
 * a generic failure each period. Or it is below the relay's node floor (NodeCompatFloor, told by the main loop). The
 * owner's status page reads Due() (projects/home-node HN006). Thread-safe.
 */
class NodeUpgradeNotice {
public:
  /** Logs Message(`origin`) as an ERROR the first time `origin` is noted; true then, false after. */
  bool Note(const std::string& origin);
  /** "this pp-node is too old for the relay at <origin>: upgrade it". */
  static std::string Message(const std::string& origin);

  /** The relay's node floor (NodeCompatFloor::Floor) while this node is below it; empty: not below. */
  void SetBelowFloor(std::string floor);

  /**
   * Why an update is due, as a sentence for the owner; empty: none known. Below the floor first, then the first relay
   * that answered 426.
   */
  std::string Due() const;

private:
  mutable std::mutex mutex_;
  std::set<std::string> noted_;
  std::string first_noted_;
  std::string below_floor_;
};

} // namespace pp::node
