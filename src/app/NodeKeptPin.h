#pragma once

#include "core/base/Secret.h"

#include "common/Error.h"

#include <optional>
#include <string>
#include "node/Names.h"

namespace pp::node {
using namespace ::pp::core;

/**
 * The PIN a node keeps so it starts again by itself after a restart (projects/home-node HN004 and its detail). A start
 * takes the PIN from `--pin`, then `PP_PIN`, then this file. It is written once, by the first-run page; an operator who
 * sets `--pin` or `PP_PIN` never needs it.
 *
 * Where: `PP_NODE_PIN_FILE` (the Debian unit: a state folder of its own; compose: a second named volume), else
 * `<data dir>/pp-node-pin` (a container screen that gives one volume). Only there, inside the data folder, does a copy
 * of the data folder hold the PIN; the page says which case holds (KeptPinInsideDataDir).
 */
inline constexpr char kKeptPinFileEnv[] = "PP_NODE_PIN_FILE";
inline constexpr char kKeptPinFileName[] = "pp-node-pin";

/** Where a PIN is kept, as the home page says it: the file, and whether a copy of the data folder holds it too. */
struct KeptPinPlace {
  std::string path;
  bool inside_data_dir = false;
};

/** The kept PIN's path: `PP_NODE_PIN_FILE` when set, else `<data_dir>/pp-node-pin`. */
std::string KeptPinPath(const std::string& data_dir);

/**
 * The kept PIN: nullopt when there is no file. An error when the file is there but cannot be read, is empty, or can be
 * read by anyone but its owner (a PIN others could read is not kept: the node says so rather than use it).
 */
Roe<std::optional<SecretText>> ReadKeptPin(const std::string& path);

/**
 * Keeps `pin` at `path`: mode 0600, written beside and renamed over, so a reader sees the old file or the new one; a
 * folder it makes is 0700.
 */
Roe<void> KeepPin(const std::string& path, const SecretText& pin);

/** Whether `path` is inside `data_dir`: then a copy of the data folder holds the PIN too. */
bool KeptPinInsideDataDir(const std::string& path, const std::string& data_dir);

} // namespace pp::node
