#pragma once

// One ledger node's reads as the checked ledger takes them (projects/relay-payment RP012): pp-ledger's client calls,
// behind an interface so that a test can stand in a node that lies. Internal to the ledger capability: pp-ledger's
// types stay here.

#include "ledger/client/Client.h"
#include "ledger/ledger/Ledger.h"

#include "common/Error.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace pp::node::ledger {
using namespace ::pp::core;

/** What one node answers. Nothing here is believed: CheckedLedger checks every answer before it uses it. */
class LedgerSource {
public:
  virtual ~LedgerSource() = default;
  /** For the log: the node's address. */
  virtual const std::string& Name() const = 0;

  virtual Roe<::pp::ledger::Client::BeaconState> BeaconState() = 0;
  virtual Roe<::pp::ledger::Ledger::ChainNode> Block(uint64_t id) = 0;
  virtual Roe<::pp::ledger::Client::AuthorityProof> AuthorityProof(uint64_t up_to_block) = 0;
  virtual Roe<::pp::ledger::Client::AccountProof> AccountProof(uint64_t account) = 0;
};

/**
 * A node read through pp-ledger's client: `make` gives the client (made once, on first use; an error when it can't
 * be made, then made again on the next read).
 */
std::unique_ptr<LedgerSource> ClientSource(std::string name,
                                           std::function<Roe<std::unique_ptr<::pp::ledger::Client>>()> make);

} // namespace pp::node::ledger
