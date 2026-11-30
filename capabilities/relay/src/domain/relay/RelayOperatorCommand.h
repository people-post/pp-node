#pragma once

#include "foundation/crypto/CryptoTypes.h"

#include <cstdint>
#include <functional>
#include <ostream>
#include <string>
#include <vector>
#include "common/PbrCompat.h"

namespace pbr::relay {

/** What `pp-node operator …` knows of the node: its transport key and where its files are. */
struct OperatorNode {
  /** The node's own identity key (typed): the relay's transport key. */
  ByteVector transport_typed;
  std::string peer_id;
  /** `<profile dir>/relay`. */
  std::string relay_dir;
  /** The node's data root: an operator key never goes inside it. */
  std::string data_dir;
  /** Epoch milliseconds. */
  std::function<int64_t()> clock;
};

/** The usage text (`pp-node operator --help`). */
std::string OperatorUsage();

/**
 * Runs `pp-node operator <command> [args]` (projects/node-relay NR012) with the node's keys open:
 *
 *   request [--out <file>]                      the request file (public keys only), to stdout or <file>
 *   install <file> [--new-relay-id]             check and install a certificate as <profile dir>/relay/relay.cert
 *   self-certify --operator-key <file> [--owner account:…] [--new-relay-id]
 *                                               one person, one key: the next certificate signed by <file>'s key
 *                                               (made the first time, outside the data folder), then installed
 *
 * Returns the exit code: 0 done, 1 refused (the reason on `err`), 2 a usage error.
 */
int RunOperatorCommand(const std::vector<std::string>& args, const OperatorNode& node, std::ostream& out,
                       std::ostream& err);

} // namespace pbr::relay
