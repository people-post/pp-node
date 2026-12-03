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
  }
  logging::getLogger("pp-node").error << Message(origin);
  return true;
}

std::string NodeUpgradeNotice::Message(const std::string& origin) {
  return "this pp-node is too old for the relay at " + origin +
         ": upgrade it (the relay answers its registration and heartbeats 426 client_upgrade_required)";
}

} // namespace pp::node
