#include "app/NodeUpgradeNotice.h"

#include "common/Logger.h"

#include <chrono>
#include <utility>

#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

NodeUpgradeNotice::NodeUpgradeNotice(std::function<int64_t()> steady_ms) : steady_ms_(std::move(steady_ms)) {}

int64_t NodeUpgradeNotice::Now() const {
  if (steady_ms_) {
    return steady_ms_();
  }
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

bool NodeUpgradeNotice::Note(const std::string& origin) {
  {
    std::lock_guard lock(mutex_);
    last_noted_ms_ = Now();
    if (last_noted_ms_ == 0) {
      last_noted_ms_ = 1; // 0 says none
    }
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
         ": upgrade it (the relay answers its registration and heartbeats 426 client_upgrade_required; the node asks "
         "it again once a day)";
}

bool NodeUpgradeNotice::CallsHeld() const {
  std::lock_guard lock(mutex_);
  return last_noted_ms_ != 0 && Now() - last_noted_ms_ < kHoldMs;
}

void NodeUpgradeNotice::Cleared() {
  std::lock_guard lock(mutex_);
  noted_.clear();
  first_noted_.clear();
  last_noted_ms_ = 0;
}

std::string NodeUpgradeNotice::Due() const {
  std::lock_guard lock(mutex_);
  if (!first_noted_.empty()) {
    return "the relay at " + first_noted_ +
           " says this pp-node is too old for it, so it is not listed there until it "
           "is updated.";
  }
  return {};
}

} // namespace pp::node
