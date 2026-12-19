#pragma once

// pp-node-lab-client's store commands (tools/lab/README.md; projects/store PHASES step 8): the store's calls and its
// bytes as an app makes them, with pp-cpp-core's RelayStoreClient and RelayStoreTransfer, and a link to a node that
// runs through another (a circuit's carrier), so a scenario sees what the node answers on each kind of link.

#include "mesh/l4/circuit/client/CircuitClientCoordinator.h"

#include "amp/L3/ChannelSession.h"
#include "amp/link/AmpRuntime.h"
#include "amp/link/ProtocolPort.h"

#include "common/Value.h"

#include <functional>
#include <map>
#include <memory>
#include <string>

namespace pp::node::lab {

using ::pp::common::Object;

struct LabAccount;

class LabStore {
public:
  struct Deps {
    pp::amp::AmpRuntime* runtime = nullptr;
    mesh::CircuitClientCoordinator* circuit = nullptr;
    const LabAccount* account = nullptr;
    /** Pumps the stack until `done()` or `timeout_ms`: whether it was done. */
    std::function<bool(const std::function<bool()>& done, int timeout_ms)> until;
    /** One turn of the stack, and the events it raised. */
    std::function<void()> turn;
  };

  explicit LabStore(Deps deps);
  ~LabStore();
  LabStore(const LabStore&) = delete;
  LabStore& operator=(const LabStore&) = delete;

  /** Whether `cmd` is one of these: `store_hold`, `store_put`, `store_get`, `store_list`, `carrier`. */
  static bool Handles(const std::string& cmd);
  Object Handle(const Object& command);
  /** Closes the carriers it opened. */
  void Stop();

private:
  Object Hold(const Object& command);
  Object Put(const Object& command);
  Object Get(const Object& command);
  Object List(const Object& command);
  Object Carrier(const Object& command);

  /** Runs `work` on a thread of its own while the stack is pumped here (core's clients block). */
  void Blocking(const std::function<void()>& work);
  std::shared_ptr<pp::amp::ProtocolPort> RelayPort();
  std::shared_ptr<pp::amp::ProtocolPort> StorePort();

  struct Bridge {
    mesh::CircuitTunnelId id;
    std::shared_ptr<pp::amp::ChannelSession> session;
  };

  Deps deps_;
  std::shared_ptr<pp::amp::ProtocolPort> relay_port_;
  std::shared_ptr<pp::amp::ProtocolPort> store_port_;
  /** The carriers it holds, by the node each reaches. */
  std::map<std::string, Bridge> carriers_;
};

} // namespace pp::node::lab
