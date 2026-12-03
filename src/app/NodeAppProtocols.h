#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace pp::node {

/**
 * The protocols this node's services serve on its mesh links, combined (projects/node-services SV007): the ledger
 * role and the relay role each set their own, and the node advertises them all. MeshHost::SetAppProtocols replaces
 * the whole list, so neither may call it alone: one would withdraw the other's.
 *
 * Each owner gets a setter (For); a call replaces that owner's protocols and applies the union, sorted, once. Any
 * thread; setters stay safe to call after this object is gone (they share its state), so a service stopping late
 * never reaches freed memory.
 */
class NodeAppProtocols {
public:
  using Apply = std::function<void(std::vector<std::string>)>;
  using Setter = std::function<void(std::vector<std::string>)>;

  /** `apply` gets every change of the union (MeshHost::SetAppProtocols). */
  explicit NodeAppProtocols(Apply apply);

  /** The setter of `owner`'s protocols ("ledger", "relay"). */
  Setter For(const std::string& owner);
  /** What is advertised now. */
  std::vector<std::string> All() const;

private:
  struct State;
  std::shared_ptr<State> state_;
};

} // namespace pp::node
