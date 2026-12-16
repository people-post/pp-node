#pragma once

#include "common/Error.h"

#include <optional>
#include <string>
#include <string_view>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * The reset (projects/home-node HN003, DESIGN § 4): it asks for the box, not the PIN, since a wrong claimer set the PIN
 * too. Three ways ask for it:
 *
 * - **The reset file** at `PP_NODE_RESET_FILE` (the Pi image: its boot partition), else `<data dir>/pp-node-reset`.
 *   Its content does not matter. It is removed first, so a reset that fails does not repeat at every start.
 * - **`PP_NODE_RESET`** set (a container screen's setting). Each value resets once: the node records the value it
 *   applied, so a setting left on does not reset every restart. Unset, the record goes, and the next value resets again.
 * - **`pp-node operator reset`**, with the node stopped.
 *
 * A reset moves the node's data (all of the data folder but its lock, the earlier reset folders and the record) and the
 * kept PIN aside, into `<data dir>/reset-<UTC time>/`: kept, not deleted. The node then starts as a new node, in
 * first-run mode where that is on.
 */
inline constexpr char kResetFileEnv[] = "PP_NODE_RESET_FILE";
inline constexpr char kResetFileName[] = "pp-node-reset";
inline constexpr char kResetEnv[] = "PP_NODE_RESET";
inline constexpr char kResetRecordFileName[] = "pp-node-reset-applied";
inline constexpr char kResetAsidePrefix[] = "reset-";

/** The reset file's path: `PP_NODE_RESET_FILE` when set, else `<data_dir>/pp-node-reset`. */
std::string ResetFilePath(const std::string& data_dir);

/**
 * Why this start resets ("the reset file …", "PP_NODE_RESET=…"), or nullopt. With PP_NODE_RESET unset (or empty) it
 * drops the record of the value last applied.
 */
std::optional<std::string> ResetAsked(const std::string& data_dir, const std::string& reset_file);

/**
 * Moves the data and the kept PIN aside (see above) and returns the folder they went to. Removes the reset file
 * first (an error, with nothing moved, when it cannot) and records PP_NODE_RESET's value when set. `keep` names one
 * more entry of the data folder that stays (its lock file).
 */
Roe<std::string> ResetNodeData(const std::string& data_dir, const std::string& kept_pin_path,
                               const std::string& reset_file, std::string_view keep);

} // namespace pp::node
