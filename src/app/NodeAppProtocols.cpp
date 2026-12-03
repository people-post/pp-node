#include "app/NodeAppProtocols.h"

#include <map>
#include <mutex>
#include <set>
#include <utility>

namespace pp::node {

struct NodeAppProtocols::State {
  mutable std::mutex mu;
  Apply apply;
  std::map<std::string, std::vector<std::string>> by_owner;

  std::vector<std::string> UnionLocked() const {
    std::set<std::string> all;
    for (const auto& [owner, protocols] : by_owner) {
      (void)owner;
      all.insert(protocols.begin(), protocols.end());
    }
    return {all.begin(), all.end()};
  }
};

NodeAppProtocols::NodeAppProtocols(Apply apply) : state_(std::make_shared<State>()) {
  state_->apply = std::move(apply);
}

NodeAppProtocols::Setter NodeAppProtocols::For(const std::string& owner) {
  return [state = state_, owner](std::vector<std::string> protocols) {
    const std::lock_guard<std::mutex> lock(state->mu);
    state->by_owner[owner] = std::move(protocols);
    if (state->apply) {
      state->apply(state->UnionLocked()); // under the lock: two owners' changes apply in the order they happened
    }
  };
}

std::vector<std::string> NodeAppProtocols::All() const {
  const std::lock_guard<std::mutex> lock(state_->mu);
  return state_->UnionLocked();
}

} // namespace pp::node
