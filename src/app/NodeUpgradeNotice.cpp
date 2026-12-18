#include "app/NodeUpgradeNotice.h"

#include "common/Logger.h"

#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

bool NodeUpgradeNotice::Note(const std::string& origin) {
  {
    std::lock_guard lock(mutex_);
    if (!noted_.insert(origin).second) {
      return false;
    }
    if (first_noted_.empty()) {
      first_noted_ = origin;
    }
  }
  logging::getLogger("pp-node").error << Message(origin);
  return true;
}

std::string NodeUpgradeNotice::Message(const std::string& origin) {
  return "this pp-node is too old for the relay at " + origin +
         ": upgrade it (the relay answers its registration and heartbeats 426 client_upgrade_required)";
}

void NodeUpgradeNotice::SetBelowFloor(std::string floor) {
  std::lock_guard lock(mutex_);
  below_floor_ = std::move(floor);
}

std::string NodeUpgradeNotice::Due() const {
  std::lock_guard lock(mutex_);
  if (!below_floor_.empty()) {
    return "the relay it registers at takes pp-node " + below_floor_ +
           " or newer, so it is not listed there until it is updated.";
  }
  if (!first_noted_.empty()) {
    return "the relay at " + first_noted_ + " says this pp-node is too old for it.";
  }
  return {};
}

} // namespace pp::node
