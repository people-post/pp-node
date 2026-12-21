#pragma once

#include "core/crypto/CryptoTypes.h"

#include <cstdint>
#include <functional>
#include <ostream>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::relay {
using namespace ::pp::core;

/** What `pp-node operator …` knows of the node: its transport key and where its files are. */
struct OperatorNode {
  /** The node's own identity key (typed): the relay's transport key. */
  core::ByteVector transport_typed;
  std::string peer_id;
  /** `<profile dir>/relay`. */
  std::string relay_dir;
  /** The node's data root: an operator key never goes inside it. */
  std::string data_dir;
  /** Epoch milliseconds. */
  std::function<int64_t()> clock;
  /** The node's public multiaddrs (`mesh.advertise_multiaddrs`): the link's hints when `--addr` names none. */
  std::vector<std::string> advertise_addrs;
};

/** The usage text (`pp-node operator --help`). */
std::string OperatorUsage();

/**
 * Runs `pp-node operator <command> [args]` (projects/node-relay NR012) with the node's keys open:
 *
 *   request [--out <file>] [--name <name>]      the request card (`relay-host`, public keys only, signed by the
 *                                               relay's signing key), to stdout or a new <file>; its fingerprint
 *   install <file> [--new-relay-id]             check and install a certificate (`.ppcert`, or the text form) as
 *                                               <profile dir>/relay/relay.cert
 *   self-certify --operator-key <file> [--owner account:…] [--new-relay-id]
 *                                               one person, one key: the next certificate signed by <file>'s key
 *                                               (made the first time, outside the data folder), then installed
 *   link [--addr <multiaddr>]…                  the relay's link (pp-specs contracts/relay/LINK.md) from the installed
 *                                               certificate, with the given hints, else the advertised multiaddrs
 *   offers                                      the offers held (projects/relay-payment)
 *   payments [--account <id>]                   paid time, the quotes, and each ledger cursor
 *   payments reread <network> <pay_to> --from <height>
 *                                               moves a cursor to <height>, its link unchecked (after a rewind)
 *   members                                     the registrations and each one's standing (NR008)
 *   remove <account>                            the owner's revoke, offline (`delete_mail` 0): collect-only, and a new
 *                                               invite needed (no receipt revoke, no services' clean-up)
 *
 * Returns the exit code: 0 done, 1 refused (the reason on `err`), 2 a usage error.
 */
int RunOperatorCommand(const std::vector<std::string>& args, const OperatorNode& node, std::ostream& out,
                       std::ostream& err);

} // namespace pp::node::relay
