#pragma once

#include <functional>
#include <cstdint>
#include <ostream>
#include <string>
#include <vector>
#include "node/Names.h"

namespace pp::node::store {

/** The usage text of `pp-node operator store` (part of `pp-node operator --help`). */
std::string StoreOperatorUsage();

/**
 * Runs `pp-node operator store [<command>]` (projects/store DESIGN § 11) on `<profile dir>/store`, the node stopped,
 * so nothing else has it open:
 *
 *   (none)                     what the store keeps: blobs by state, bytes, holds, reports waiting
 *   accounts [--account <id>]  each account's holds and bytes; with --account, its holds
 *   purge <account>            ends every hold of the account and its grace (abuse: the tool for blobs that are
 *                              not public)
 *   reports                    the reports of public blobs, newest first
 *   dismiss <blob_id>          drops a blob's reports (looked at, kept as it is)
 *   withhold <blob_id> [--delete]
 *                              reads and new holds of it answer blob_withheld; --delete ends its holds too, so its
 *                              bytes go at the next start
 *   unwithhold <blob_id>       serves it again
 *
 * `args` are what follows `store`. Returns the exit code: 0 done, 1 refused (the reason on `err`), 2 a usage error.
 */
int RunStoreOperatorCommand(const std::vector<std::string>& args, const std::string& store_dir,
                            const std::function<int64_t()>& clock, std::ostream& out, std::ostream& err);

} // namespace pp::node::store
